/* SPDX-License-Identifier: MIT */
#include "terrain_region.h"
#include "game_layout.h"
#include "snapshot.h"
#include "platform.h"
#include <stdlib.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>



enum {
    WORLD_SIDE = 2048, TABLE_SIDE = 64, TABLE_COUNT = 4096, SLOT_COUNT = 256,
    MAP_FLAGS = 0x60ac4, SLOT_TABLE = 0x6000030, VOXELS = 0x6000018,
    SLOT_META = 0x6001038, SLOT_READY = 0xc038, SLOT_STRIDE = 0xc040,
    STABLE_FRAMES = 8, MAP_MAX_CELLS = 128, PNG_BUDGET_US = 2000, HANDLES_PER_STEP = 128,
    OBJECT_COLLECTION = 0x6c050b0, OBJECT_INDICES = 0x18, OBJECT_CHUNKS = 0x320018,
    OBJECT_COUNT = 0x640020, OBJECT_CAPACITY = 0xc8000, OBJECT_RECORD_BYTES = 16,
    OBJECT_HEADS = 0x6000038, LIVE_RAW_BYTES = 128 * LIVE_PLANE * 3
};
enum Point { BULK_BEGIN, BULK_END, EDIT, EDIT_CONSUMED, OBJECT_PLACED, OBJECT_REMOVE_ENTER, OBJECT_REMOVE_EXIT };
typedef struct {
    uint64_t world, map, saved;
    uint32_t mode;
    uint8_t area, layer, ceiling, flags[3];
} Scope;
static struct {
    unsigned cells;
    int16_t bounds[4];
    uint8_t explored[MAP_MAX_CELLS * MAP_MAX_CELLS];
} exporting;
static const MtHost *api;
static MtMod *mod;
static uint64_t main_base;
static bool qualified;
static Scope last_scope;
static unsigned stable_frames;
static atomic_uint bulk_active, rebuild_generation, terrain_edits;
static _Thread_local unsigned bulk_depth;
static PlatformRwLock dirty_lock = PLATFORM_RWLOCK_INIT;
static struct {
    uint64_t map, world;
    unsigned layer, count, cursor, object_count;
    uint64_t chunks[LIVE_CHUNKS/64];
    uint8_t retries[LIVE_CHUNKS];
    uint64_t cells[1024];
} dirty;
static uint8_t patch_blocks[LIVE_RAW_BYTES], capture_blocks[LIVE_RAW_BYTES];

static atomic_uint object_events;
static _Thread_local struct { uint64_t world; unsigned chunk; bool valid; } removal;
static bool audit_pressed, audit_requested;

static void dirty_scope(uint64_t map, uint64_t world, unsigned layer) {
    platform_rwlock_write(&dirty_lock);
    memset(&dirty, 0, sizeof dirty);
    dirty.map = map;
    dirty.world = world;
    dirty.layer = layer;
    platform_rwlock_write_unlock(&dirty_lock);
}

static void mark_dirty(unsigned cell) {
    uint64_t *bits = &dirty.cells[cell/64], mask = UINT64_C(1) << (cell%64);
    if (!(*bits & mask)) {
        *bits |= mask;
        ++dirty.count;
    }
}

static int take_dirty(void) {
    int cell = -1;
    platform_rwlock_write(&dirty_lock);
    if (dirty.count) {
        while (!dirty.cells[dirty.cursor]) dirty.cursor = (dirty.cursor + 1) % 1024;
        uint64_t bits = dirty.cells[dirty.cursor];
        unsigned bit = __builtin_ctzll(bits);
        cell = (int)(dirty.cursor*64 + bit);
        dirty.cells[dirty.cursor] = bits & (bits - 1);
        dirty.cursor = (dirty.cursor + 1) % 1024;
        --dirty.count;
    }
    platform_rwlock_write_unlock(&dirty_lock);
    return cell;
}
static bool read_at(uint64_t addr, void *out, size_t size) {
    return addr && addr <= UINT64_MAX - size && api->mem_read(addr, out, size) == MT_OK;
}

static uint64_t ptr(uint64_t addr) {
    uint64_t value = 0;
    return read_at(addr, &value, sizeof value) ? value : 0;
}

static uint32_t word(uint64_t addr) {
    uint32_t value = 0;
    return read_at(addr, &value, sizeof value) ? value : 0;
}

static void log_line(const char *format, ...) {
    char line[480];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    api->log(mod, MT_LOG_INFO, line);
}

static uint64_t now_us(void) {
#ifdef _WIN32
    LARGE_INTEGER tick, rate;
    if (!QueryPerformanceCounter(&tick) || !QueryPerformanceFrequency(&rate) || rate.QuadPart <= 0) return 0;
    uint64_t freq = (uint64_t)rate.QuadPart, value = (uint64_t)tick.QuadPart;
    return value / freq * 1000000 + value % freq * 1000000 / freq;
#else
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value)) return 0;
    return (uint64_t)value.tv_sec * 1000000 + (uint64_t)value.tv_nsec / 1000;
#endif
}


static bool event_chunk(uint64_t collection, uint64_t pointer, unsigned *chunk) {
    uint64_t pool = ptr(main_base + G->object_pool);
    if (!collection || !pool || pointer < pool || (pointer-pool) % OBJECT_RECORD_BYTES ||
        (pointer-pool) / OBJECT_RECORD_BYTES >= OBJECT_CAPACITY) return false;
    unsigned record = (unsigned)((pointer-pool) / OBJECT_RECORD_BYTES);
    uint32_t words[4], index, entry;
    if (!record || !read_at(pointer, words, sizeof words)) return false;
    unsigned handle = (words[2] >> 4) & 0xfffff;
    if (!handle || handle >= OBJECT_CAPACITY ||
        !read_at(collection + OBJECT_INDICES + 4ull*handle, &index, sizeof index) || index != record ||
        !read_at(collection + OBJECT_CHUNKS + 4ull*handle, &entry, sizeof entry)) return false;
    *chunk = entry & 0xfff;
    return true;
}

static void queue_objects(uint64_t world, unsigned chunk, bool native) {
    platform_rwlock_write(&dirty_lock);
    if (world && world == dirty.world) {
        uint64_t mask = UINT64_C(1) << (chunk%64);
        if (!(dirty.chunks[chunk/64] & mask)) {
            dirty.chunks[chunk/64] |= mask;
            ++dirty.object_count;
        }
        if (native) {
            dirty.retries[chunk] = 0;
            atomic_fetch_add(&object_events, 1);
        }
    }
    platform_rwlock_write_unlock(&dirty_lock);
}

static bool objects_pending(void) {
    platform_rwlock_read(&dirty_lock);
    bool pending = dirty.object_count != 0;
    platform_rwlock_read_unlock(&dirty_lock);
    return pending;
}

static int take_object_chunk(void) {
    int chunk = -1;
    platform_rwlock_write(&dirty_lock);
    if (dirty.object_count) {
        unsigned word = 0;
        while (!dirty.chunks[word]) ++word;
        chunk = (int)(word*64 + __builtin_ctzll(dirty.chunks[word]));
        dirty.chunks[word] &= dirty.chunks[word] - 1;
        --dirty.object_count;
    }
    platform_rwlock_write_unlock(&dirty_lock);
    return chunk;
}

static int observe(MtHookCtx *ctx, void *user) {
    switch ((enum Point)(uintptr_t)user) {
    case BULK_BEGIN:
        if (!bulk_depth++) atomic_fetch_add(&bulk_active, 1);
        break;
    case BULK_END:
        if (bulk_depth && !--bulk_depth) {
            atomic_fetch_add(&rebuild_generation, 1);
            atomic_fetch_sub(&bulk_active, 1);
        }
        break;
    case EDIT:
        atomic_fetch_add(&terrain_edits, 1);
        break;
    case EDIT_CONSUMED: {
        /* x19 is the map; x21 retains the queue key after classification.
           The key is two uint16 cell coordinates and the uint8 terrain level. */
        uint64_t packed = api->reg_get(ctx, 21), map = api->reg_get(ctx, 19);
        unsigned x = packed & 0xffff, z = (packed >> 16) & 0xffff, layer = (packed >> 32) & 255;
        if (x >= 256 || z >= 256) break;
        platform_rwlock_write(&dirty_lock);
        if (map && map == dirty.map && layer == dirty.layer) mark_dirty(z*256 + x);
        platform_rwlock_write_unlock(&dirty_lock);
        break;
    }
    case OBJECT_PLACED: {
        uint64_t world = ptr(main_base + G->world);
        unsigned chunk;
        if (world && event_chunk(ptr(world + OBJECT_COLLECTION), api->reg_get(ctx, 23), &chunk))
            queue_objects(world, chunk, true);
        break;
    }
    case OBJECT_REMOVE_ENTER:
        removal.world = ptr(main_base + G->world);
        removal.valid = removal.world && ptr(removal.world + OBJECT_COLLECTION) == api->reg_get(ctx, 0) &&
                        event_chunk(api->reg_get(ctx, 0), api->reg_get(ctx, 1), &removal.chunk);
        break;
    case OBJECT_REMOVE_EXIT:
        if (removal.valid) queue_objects(removal.world, removal.chunk, true);
        removal.valid = false;
        break;
    }
    return MT_CONTINUE;
}

static bool slot_ready(uint64_t backing) {
    uint8_t ready = 0;
    return read_at(backing + SLOT_READY, &ready, 1) && ready;
}
/* AREA TEST BUILD: the 1..5 area limit is lifted for layer 1 so that Palette Town,
   Cloud Islands and Dream Islands are attempted. Every rejection names its reason
   so a test log shows where an unsupported area stops. */
static const char *scope_reason;
static uint8_t scope_stage;

static bool get_scope(Scope *s) {
    uint64_t game = ptr(main_base + G->game), ui = ptr(main_base + G->ui);
    uint64_t map = ui ? ptr(ui + G->ui_renderer) : 0;
    uint8_t stage = 0;
    uint32_t available = 0;
    *s = (Scope){.map = map};
    scope_stage = 0;
    if (!game) { scope_reason = "no game state"; return false; }
    if (!map) { scope_reason = "no map object"; return false; }
    if (!read_at(game + G->game_stage, &stage, 1)) { scope_reason = "stage unreadable"; return false; }
    scope_stage = stage;
    if (!read_at(game + G->game_permissions, &available, sizeof available) || !available) {
        scope_reason = "game not available"; return false;
    }
    if (!read_at(map + 0xc, &s->area, 1) || !read_at(map + 0xd, &s->layer, 1)) {
        scope_reason = "map area unreadable"; return false;
    }
    if (stage != s->area) { scope_reason = "map area differs from stage"; return false; }
    if (s->area < 1) { scope_reason = "area zero"; return false; }
    if (s->layer < 1 || s->layer > 2) { scope_reason = "layer out of range"; return false; }
    if (!read_at(map + MAP_FLAGS, s->flags, sizeof s->flags)) { scope_reason = "map flags unreadable"; return false; }
    if (!ptr(map + G->map_record) || !ptr(map + G->map_record + 8)) { scope_reason = "map buffers missing"; return false; }
    s->ceiling = 128;
    if (s->layer == 2) {
        if (s->area != 3 && s->area != 5) { scope_reason = "second layer only checked in areas 3 and 5"; return false; }
        uint64_t params = ptr(main_base + G->params);
        uint64_t table = params ? ptr(params + 0x18) : 0;
        s->ceiling = table ? word(table + (s->area == 5 ? 0x398 : 0x150)) & 255 : 0;
    }
    s->world = ptr(main_base + G->world);
    s->saved = ptr(main_base + G->saved);
    s->mode = G->game_mode ? word(game + G->game_mode) : 0;
    if (!s->world) { scope_reason = "no world"; return false; }
    if (!s->saved) { scope_reason = "no saved data"; return false; }
    if (!s->ceiling || s->ceiling > 128) { scope_reason = "ceiling out of range"; return false; }
    scope_reason = NULL;
    return true;
}

static bool same_scope(const Scope *a, const Scope *b) {
    return a->map == b->map && a->world == b->world && a->saved == b->saved &&
           a->area == b->area && a->layer == b->layer && a->ceiling == b->ceiling &&
           a->mode == b->mode && !memcmp(a->flags, b->flags, sizeof a->flags);
}

static bool call(unsigned offset, MtCall *args) {
    return api->call_guest(main_base + offset, args) == MT_OK;
}

/* The map records function (2.0.1 main+0x6005b0) at cell (0,0) returns the first four-byte record.
   The 0x600684 slab view used at main+0x10479c0 starts eight bytes earlier. */
/* AREA TEST BUILD: why the last begin_live attempt stopped, for the diagnostic line. */
static const char *begin_reason;
static int16_t begin_bounds[4];
static unsigned begin_explored, begin_override;

static bool map_rect(const Scope *s, uint64_t *records, int *cell_x, int *cell_z, unsigned *cells) {
    MtCall args = {.x = {s->saved + G->saved_map_records, s->area, (uint64_t)s->layer << 32}};
    int16_t bounds[4];
    memset(begin_bounds, 0, sizeof begin_bounds);
    if (!call(G->map_records_fn, &args) || !args.x[0]) { begin_reason = "no map records for this area"; return false; }
    if (!read_at(args.x[0] + 0x40000, bounds, sizeof bounds)) { begin_reason = "map bounds unreadable"; return false; }
    memcpy(begin_bounds, bounds, sizeof bounds);
    int width = bounds[2] - bounds[0], height = bounds[3] - bounds[1];
    if (width <= 0 || height <= 0 || bounds[0] < 0 || bounds[1] < 0 ||
        bounds[2] > 256 || bounds[3] > 256) { begin_reason = "map bounds empty or out of range"; return false; }
    memcpy(exporting.bounds, bounds, sizeof bounds);
    *cells = width < 64 && height < 64 ? 64 : 128;
    *cell_x = (bounds[0] + bounds[2]) / 2 - (int)*cells / 2;
    *cell_z = (bounds[1] + bounds[3]) / 2 - (int)*cells / 2;
    *records = args.x[0];
    return true;
}

static bool export_mask(const Scope *s, uint64_t records, int cell_x, int cell_z, unsigned cells) {
    const int first = cell_x < 0 ? 0 : cell_x;
    int end = cell_x + (int)cells;
    if (end > 256) end = 256;
    size_t count = (size_t)(end - first);
    uint16_t row[MAP_MAX_CELLS * 2];
    bool override = s->flags[0] || s->flags[1] || s->flags[2];
    begin_override = override;
    begin_explored = 0;
    for (unsigned z = 0; z < cells; ++z) {
        int cz = cell_z + (int)z;
        if (cz < 0 || cz >= 256) continue;
        if (!read_at(records + 4 * (cz * 256 + first), row, count * 4)) {
            begin_reason = "exploration records unreadable";
            return false;
        }
        for (size_t x = 0; x < count; ++x)
            {
            int cx = first + (int)x;
            bool inside = cx >= exporting.bounds[0] && cx < exporting.bounds[2] &&
                          cz >= exporting.bounds[1] && cz < exporting.bounds[3];
            exporting.explored[z * cells + (unsigned)(first - cell_x) + x] =
                (row[2 * x] & 0x8000) || (override && inside);
            begin_explored += exporting.explored[z * cells + (unsigned)(first - cell_x) + x];
        }
    }
    return true;
}

static LiveMap *live_capture;
static unsigned live_chunk, live_handle, live_handle_end, expected_chunks, copied_chunks, missing_chunks;
static uint64_t live_table, live_voxels, live_collection, live_pool, live_started, live_work, next_attempt;
static unsigned live_edits, live_rebuild;
static bool live_submitted;
/* Explored chunks the game had not made resident during the capture. They start
   blank and are filled through the cell patch path once their voxels can be read. */
static uint64_t unread[(TABLE_COUNT + 63) / 64];
static unsigned unread_count, unread_cursor;
static uint64_t next_unread_attempt;

static bool exposed(int x, int z) {
    unsigned lx = (unsigned)(x - live_capture->x), lz = (unsigned)(z - live_capture->z);
    return lx < live_capture->side && lz < live_capture->side &&
           exporting.explored[lz / 8 * exporting.cells + lx / 8];
}

static void cancel_capture(uint64_t frame, const char *reason) {
    if (live_capture) {
        log_line("LiveMap capture retry reason=%s chunks=%u/%u missing=%u", reason,
                 copied_chunks, expected_chunks, missing_chunks);
        live_map_free(live_capture);
        live_capture = NULL;
    }
    next_attempt = frame + 60;
}

static bool begin_live(const Scope *scope) {
    int cell_x, cell_z;
    uint64_t records;
    begin_reason = NULL;
    begin_explored = begin_override = 0;
    if (!map_rect(scope, &records, &cell_x, &cell_z, &exporting.cells)) return false;
    memset(exporting.explored, 0, sizeof exporting.explored);
    if (!export_mask(scope, records, cell_x, cell_z, exporting.cells)) return false;
    live_voxels = ptr(scope->world + VOXELS);
    live_table = ptr(scope->world + SLOT_TABLE);
    live_collection = ptr(scope->world + OBJECT_COLLECTION);
    live_pool = ptr(main_base + G->object_pool);
    live_handle_end = live_collection ? word(live_collection + OBJECT_COUNT) : 0;
    if (!live_table || !live_voxels) { begin_reason = "voxel tables missing"; return false; }
    if (!live_collection || !live_pool || !live_handle_end || live_handle_end > OBJECT_CAPACITY) {
        begin_reason = "object tables missing";
        return false;
    }

    LiveMap *map = calloc(1, sizeof *map);
    if (!map) { begin_reason = "out of memory"; return false; }
    *map = (LiveMap){.area = scope->area, .layer = scope->layer, .ceiling = scope->ceiling,
                     .x = cell_x * 8, .z = cell_z * 8, .side = exporting.cells * 8,
                     .min_x = WORLD_SIDE, .min_z = WORLD_SIDE, .generation = snapshot_generation()};
    live_capture = map;
    expected_chunks = copied_chunks = missing_chunks = 0;
    memset(unread, 0, sizeof unread);
    unread_count = unread_cursor = 0;
    for (unsigned i = 0; i < TABLE_COUNT; ++i) {
        int x0 = (int)(i % TABLE_SIDE) * 32, z0 = (int)(i / TABLE_SIDE) * 32;
        for (unsigned j = 0; j < 16; ++j) {
            int x = x0 + (int)(j % 4) * 8, z = z0 + (int)(j / 4) * 8;
            if (!exposed(x, z)) continue;
            map->chunks[i].visible |= (uint16_t)(1u << j);
            if (x < map->min_x) map->min_x = x;
            if (z < map->min_z) map->min_z = z;
            if (x + 8 > map->max_x) map->max_x = x + 8;
            if (z + 8 > map->max_z) map->max_z = z + 8;
        }
        if (map->chunks[i].visible) ++expected_chunks;
    }
    if (!expected_chunks) {
        begin_reason = "no explored chunks";
        live_map_free(map);
        live_capture = NULL;
        return false;
    }
    live_edits = atomic_load(&terrain_edits);
    live_rebuild = atomic_load(&rebuild_generation);
    live_started = now_us();
    live_work = 0;
    live_chunk = 0;
    live_handle = 1;
    log_line("LiveMap capture begin area=%u layer=%u ceiling=%u expected_chunks=%u bounds=%d,%d..%d,%d native_rebuild=%u",
             map->area, map->layer, map->ceiling, expected_chunks, map->min_x, map->min_z,
             map->max_x, map->max_z, live_rebuild);
    return true;
}

static bool add_object(LiveObject **items, size_t *used, size_t *allocated, LiveObject object) {
    if (*used == *allocated) {
        size_t capacity = *allocated ? *allocated * 2 : 256;
        LiveObject *next = realloc(*items, capacity * sizeof *next);
        if (!next) return false;
        *items = next;
        *allocated = capacity;
    }
    (*items)[(*used)++] = object;
    return true;
}

/* The handle and chunk indices from the native collection are copied in batches.
   Filtering by the original exploration mask happens before reading pool records. */
static bool read_object_slice(uint64_t collection, uint64_t pool, unsigned *cursor, unsigned bound,
                              LiveObject **objects, size_t *used, size_t *capacity, bool initial) {
    unsigned stop = *cursor + HANDLES_PER_STEP;
    if (stop > bound) stop = bound;
    unsigned count = stop - *cursor;
    uint32_t indices[HANDLES_PER_STEP], chunks[HANDLES_PER_STEP];
    if (!read_at(collection + OBJECT_INDICES + 4ull * *cursor, indices, 4 * count) ||
        !read_at(collection + OBJECT_CHUNKS + 4ull * *cursor, chunks, 4 * count)) return false;
    for (unsigned i = 0; i < count; ++i) {
        unsigned ci = chunks[i] & 0xfff, record = indices[i], handle = *cursor + i;
        if (!record || record >= OBJECT_CAPACITY) continue;
        if (initial ? !live_capture->chunks[ci].visible : !snapshot_chunk_visible(ci)) continue;

        uint32_t words[4];
        if (!read_at(pool + (uint64_t)record * OBJECT_RECORD_BYTES, words, sizeof words)) return false;
        unsigned variation = words[1] & 0xfff;
        if (!variation || variation == 0xfff || ((words[2] >> 4) & 0xfffff) != handle) continue;
        unsigned x = ci%64*32 + ((words[1] >> 13) & 31), z = ci/64*32 + ((words[1] >> 25) & 31);
        if (initial ? !exposed((int)x, (int)z) : !snapshot_cell_visible(z/8*256+x/8)) continue;
        LiveObject object = {(uint16_t)x, (uint16_t)z, (uint16_t)variation,
                             (uint8_t)((words[1] >> 18) & 127), (uint8_t)(words[1] >> 30), record};
        if (!add_object(objects, used, capacity, object)) return false;
    }
    *cursor = stop;
    return true;
}

static bool read_objects(void) {
    return read_object_slice(live_collection, live_pool, &live_handle, live_handle_end,
                             &live_capture->objects, &live_capture->object_count,
                             &live_capture->object_capacity, true);
}

static struct {
    uint64_t collection, pool, next_frame, work;
    unsigned bound, cursor, rebuild, events;
    LiveObject *items;
    size_t count, capacity;
} object_scan;

static void cancel_object_scan(void) {
    free(object_scan.items);
    memset(&object_scan, 0, sizeof object_scan);
}

static void step_object_scan(const Scope *scope, uint64_t frame) {
    if (!audit_requested || frame < object_scan.next_frame || objects_pending()) return;
    uint64_t collection = ptr(scope->world + OBJECT_COLLECTION);
    uint64_t pool = ptr(main_base + G->object_pool);
    unsigned bound = collection ? word(collection + OBJECT_COUNT) : 0;
    unsigned rebuild = atomic_load(&rebuild_generation), events = atomic_load(&object_events);
    if (!collection || !pool || !bound || bound > OBJECT_CAPACITY) {
        object_scan.cursor = 0;
        object_scan.next_frame = frame + 15;
        return;
    }
    if (!object_scan.cursor || collection != object_scan.collection || pool != object_scan.pool ||
        bound != object_scan.bound || rebuild != object_scan.rebuild || events != object_scan.events) {
        object_scan.collection = collection;
        object_scan.pool = pool;
        object_scan.bound = bound;
        object_scan.rebuild = rebuild;
        object_scan.events = events;
        object_scan.cursor = 1;
        object_scan.count = 0;
        object_scan.work = 0;
    }
    uint64_t started = now_us();
    for (unsigned n = 0; n < 2 && object_scan.cursor < bound; ++n) {
        if (!read_object_slice(collection, pool, &object_scan.cursor, bound,
                               &object_scan.items, &object_scan.count, &object_scan.capacity, false)) {
            object_scan.cursor = 0;
            object_scan.next_frame = frame + 15;
            return;
        }
        if (now_us() - started >= PNG_BUDGET_US) break;
    }
    object_scan.work += now_us() - started;
    if (object_scan.cursor < bound) return;

    Scope current;
    bool consistent = !atomic_load(&bulk_active) && rebuild == atomic_load(&rebuild_generation) &&
        events == atomic_load(&object_events) && !objects_pending() &&
        get_scope(&current) && same_scope(&current, scope) &&
        ptr(scope->world + OBJECT_COLLECTION) == collection && ptr(main_base + G->object_pool) == pool &&
        word(collection + OBJECT_COUNT) == bound;
    unsigned changes = 0;
    if (consistent) {
        if (object_scan.count > 1)
            qsort(object_scan.items, object_scan.count, sizeof *object_scan.items, live_object_order);
        if (snapshot_replace_objects(&object_scan.items, object_scan.count, &changes)) {
            log_line("LiveMap object audit area=%u layer=%u handles=%u objects=%llu missed=%u scan_work_us=%llu",
                     scope->area, scope->layer, bound-1, (unsigned long long)object_scan.count,
                     changes, (unsigned long long)object_scan.work);
            if (changes) object_scan.capacity = 0;
            audit_requested = false;
        }
    }
    object_scan.cursor = 0;
    object_scan.next_frame = frame + 12;
}
typedef struct { uint64_t pointer; uint32_t count, flags; } ObjectHead;

static bool read_chunk_objects(const Scope *scope, unsigned chunk, LiveObject **objects, size_t *count) {
    *objects = NULL; *count = 0;
    uint64_t pool = ptr(main_base + G->object_pool);
    uint64_t collection = ptr(scope->world + OBJECT_COLLECTION), slots = ptr(scope->world + SLOT_TABLE);
    uint16_t slot, after_slot;
    if (!pool || !collection || !slots || !read_at(slots + chunk*2, &slot, sizeof slot) || slot >= SLOT_COUNT)
        return false;
    uint64_t address = scope->world + OBJECT_HEADS + (uint64_t)slot * sizeof(ObjectHead);
    ObjectHead head, after;
    if (!read_at(address, &head, sizeof head) || head.count > 8192 || (!!head.pointer != !!head.count))
        return false;
    LiveObject *local = head.count ? malloc(head.count * sizeof *local) : NULL;
    if (head.count && !local) return false;
    uint64_t pointer = head.pointer;
    for (unsigned i = 0; i < head.count; ++i) {
        if (pointer < pool || (pointer-pool) % OBJECT_RECORD_BYTES ||
            (pointer-pool) / OBJECT_RECORD_BYTES >= OBJECT_CAPACITY) goto failed;
        unsigned record = (unsigned)((pointer-pool) / OBJECT_RECORD_BYTES);
        uint32_t words[4], index, anchor_chunk;
        if (!record || !read_at(pointer, words, sizeof words)) goto failed;
        unsigned handle = (words[2] >> 4) & 0xfffff, variation = words[1] & 0xfff;
        if (!handle || handle >= OBJECT_CAPACITY || !variation || variation == 0xfff ||
            !read_at(collection + OBJECT_INDICES + 4ull*handle, &index, sizeof index) || index != record ||
            !read_at(collection + OBJECT_CHUNKS + 4ull*handle, &anchor_chunk, sizeof anchor_chunk) ||
            (anchor_chunk & 0xfff) != chunk) goto failed;
        unsigned x = chunk%64*32 + ((words[1] >> 13) & 31), z = chunk/64*32 + ((words[1] >> 25) & 31);
        if (snapshot_cell_visible(z/8*256+x/8)) {
            local[(*count)++] = (LiveObject){(uint16_t)x, (uint16_t)z, (uint16_t)variation,
                         (uint8_t)((words[1] >> 18) & 127), (uint8_t)(words[1] >> 30), record};
        }
        /* Links are pool record indexes; a nonpositive link terminates the list. */
        int32_t link = (int32_t)words[0];
        pointer = link > 0 ? pool + (uint64_t)link * OBJECT_RECORD_BYTES : 0;
        if ((i+1 < head.count) != (pointer != 0)) goto failed;
    }
    if (!read_at(address, &after, sizeof after) || head.pointer != after.pointer || head.count != after.count ||
        !read_at(slots + chunk*2, &after_slot, sizeof after_slot) || slot != after_slot ||
        ptr(scope->world + SLOT_TABLE) != slots || ptr(scope->world + OBJECT_COLLECTION) != collection ||
        ptr(main_base + G->object_pool) != pool) goto failed;
    if (*count > 1) qsort(local, *count, sizeof *local, live_object_order);
    *objects = local;
    return true;
failed:
    free(local);
    *count = 0;
    return false;
}

static uint64_t next_object_attempt;

static void advance_object_update(const Scope *scope, uint64_t frame) {
    if (frame < next_object_attempt) return;
    int chunk = take_object_chunk();
    if (chunk < 0 || !snapshot_chunk_visible((unsigned)chunk)) return;
    unsigned events = atomic_load(&object_events), rebuild = atomic_load(&rebuild_generation);
    uint64_t started = now_us();
    LiveObject *objects;
    size_t count;
    bool read = read_chunk_objects(scope, (unsigned)chunk, &objects, &count);
    Scope current;
    bool stable = read && !atomic_load(&bulk_active) && events == atomic_load(&object_events) &&
                  rebuild == atomic_load(&rebuild_generation) && get_scope(&current) && same_scope(scope, &current);
    unsigned changes;
    if (stable && snapshot_replace_chunk((unsigned)chunk, objects, count, &changes)) {
        log_line("LiveMap object event area=%u layer=%u chunk=%d,%d records=%llu changes=%u elapsed_us=%llu",
                 scope->area, scope->layer, chunk%64, chunk/64,
                 (unsigned long long)count, changes, (unsigned long long)(now_us()-started));
    } else {
        platform_rwlock_write(&dirty_lock);
        unsigned attempts = ++dirty.retries[chunk];
        platform_rwlock_write_unlock(&dirty_lock);
        if (attempts < 4) {
            queue_objects(scope->world, (unsigned)chunk, false);
            next_object_attempt = frame + 15;
        }
        log_line("LiveMap object event %s chunk=%d,%d list_valid=%u attempts=%u",
                 attempts < 4 ? "retry" : "unresolved", chunk%64, chunk/64, read, attempts);
    }
    free(objects);
}

static bool read_chunk_into(const Scope *s, unsigned ci, uint64_t slots, uint64_t voxels, uint8_t *blocks) {
    uint16_t slot, after;
    if (!slots || !voxels) return false;
    uint64_t table = slots + ci * sizeof slot;
    if (!read_at(table, &slot, sizeof slot) || slot >= SLOT_COUNT) return false;
    uint64_t raw = voxels + (uint64_t)slot * LIVE_RAW_BYTES;
    const uint64_t backing = s->world + SLOT_META + (uint64_t)slot * SLOT_STRIDE;
    if (ptr(backing) != raw || (s->flags[2] && !slot_ready(backing))) return false;
    size_t bytes = (size_t)s->ceiling * LIVE_PLANE * 3;
    return read_at(raw, blocks, bytes) && read_at(table, &after, sizeof after) &&
           slot == after && ptr(backing) == raw;
}

static bool read_chunk(const Scope *s, unsigned ci) {
    /* Keep only the reduced columns (about 22 KB instead of up to 384 KB of voxels). */
    LiveColumns *columns = calloc(1, sizeof *columns);
    if (!columns) return false;
    /* An unreadable chunk keeps empty columns so later cell patches can fill it in. */
    live_capture->chunks[ci].columns = columns;
    if (read_chunk_into(s, ci, live_table, live_voxels, capture_blocks) &&
        snapshot_columns_read(capture_blocks, s->ceiling, columns)) return true;
    memset(columns, 0, sizeof *columns);
    if (!(unread[ci/64] >> (ci%64) & 1)) {
        unread[ci/64] |= UINT64_C(1) << (ci%64);
        ++unread_count;
    }
    return false;
}

/* Check one blank chunk now and then; once readable, queue its cells for patching. */
static void advance_unread(const Scope *s, uint64_t frame) {
    if (!unread_count || frame < next_unread_attempt || !snapshot_can_patch()) return;
    next_unread_attempt = frame + 30;
    unsigned ci = unread_cursor;
    while (!(unread[ci/64] >> (ci%64) & 1)) ci = (ci + 1) % TABLE_COUNT;
    unread_cursor = (ci + 1) % TABLE_COUNT;
    if (snapshot_chunk_visible(ci)) {
        uint64_t table = ptr(s->world + SLOT_TABLE), voxels = ptr(s->world + VOXELS);
        if (!read_chunk_into(s, ci, table, voxels, patch_blocks)) return;
        platform_rwlock_write(&dirty_lock);
        for (unsigned j = 0; j < 16; ++j) {
            unsigned cell = (ci/TABLE_SIDE*4 + j/4) * 256 + ci%TABLE_SIDE*4 + j%4;
            if (snapshot_cell_visible(cell)) mark_dirty(cell);
        }
        platform_rwlock_write_unlock(&dirty_lock);
        log_line("LiveMap unread chunk now resident chunk=%u,%u remaining=%u",
                 ci%TABLE_SIDE, ci/TABLE_SIDE, unread_count - 1);
    }
    unread[ci/64] &= ~(UINT64_C(1) << (ci%64));
    --unread_count;
}

static void advance_patch(const Scope *s, uint64_t frame) {
    if (!snapshot_can_patch() || frame < next_attempt) return;
    int cell = take_dirty();
    if (cell < 0 || !snapshot_cell_visible((unsigned)cell)) return;
    unsigned x = (unsigned)cell % 256, z = (unsigned)cell / 256, ci = z/4*64+x/4;
    uint64_t start = now_us();
    uint64_t table = ptr(s->world + SLOT_TABLE), voxels = ptr(s->world + VOXELS);
    unsigned edits = atomic_load(&terrain_edits), rebuild = atomic_load(&rebuild_generation);
    bool okay = read_chunk_into(s, ci, table, voxels, patch_blocks);
    Scope after;
    okay = okay && !atomic_load(&bulk_active) && edits == atomic_load(&terrain_edits) &&
           rebuild == atomic_load(&rebuild_generation) && get_scope(&after) && same_scope(s, &after) &&
           ptr(s->world + SLOT_TABLE) == table && ptr(s->world + VOXELS) == voxels;
    if (okay && snapshot_patch((unsigned)cell, patch_blocks, frame)) {
        log_line("LiveMap patch queued area=%u layer=%u cell=%u,%u chunks_read=1 elapsed_us=%llu",
                 s->area, s->layer, x, z, (unsigned long long)(now_us()-start));
    } else {
        platform_rwlock_write(&dirty_lock);
        mark_dirty((unsigned)cell);
        platform_rwlock_write_unlock(&dirty_lock);
        next_attempt = frame + 15;
        log_line("LiveMap patch retry cell=%u,%u source_ready=%u", x, z, okay);
    }
}

static bool live_unchanged(const Scope *scope) {
    return !atomic_load(&bulk_active) && live_rebuild == atomic_load(&rebuild_generation) &&
           live_edits == atomic_load(&terrain_edits) &&
           ptr(scope->world + SLOT_TABLE) == live_table && ptr(scope->world + VOXELS) == live_voxels &&
           ptr(scope->world + OBJECT_COLLECTION) == live_collection &&
           ptr(main_base + G->object_pool) == live_pool &&
           word(live_collection + OBJECT_COUNT) == live_handle_end;
}

static void advance_live(const Scope *scope, uint64_t frame) {
    if (!live_unchanged(scope)) { cancel_capture(frame, "source changed"); return; }
    uint64_t started = now_us();
    for (unsigned steps = 0; steps < 8; ++steps) {
        while (live_chunk < TABLE_COUNT && !live_capture->chunks[live_chunk].visible) ++live_chunk;
        if (live_chunk < TABLE_COUNT) {
            if (read_chunk(scope, live_chunk++)) ++copied_chunks;
            else ++missing_chunks;
        } else if (live_handle < live_handle_end) {
            if (!read_objects()) { cancel_capture(frame, "object read failed"); return; }
        } else break;
        if (now_us() - started >= PNG_BUDGET_US) break;
    }
    live_work += now_us() - started;
    if (live_chunk < TABLE_COUNT || live_handle < live_handle_end) return;
    /* Explored chunks the game has not loaded stay blank until they become readable,
       but a capture with no readable chunk at all is retried. */
    if (!copied_chunks || !live_unchanged(scope)) {
        cancel_capture(frame, !copied_chunks ? "no explored chunk readable" : "source changed at completion");
        return;
    }
    log_line("LiveMap capture complete area=%u layer=%u chunks=%u/%u unread=%u objects=%llu elapsed_ms=%llu work_ms=%llu",
             scope->area, scope->layer, copied_chunks, expected_chunks, missing_chunks,
             (unsigned long long)live_capture->object_count,
             (unsigned long long)((now_us() - live_started) / 1000), (unsigned long long)(live_work / 1000));
    if (live_capture->object_count > 1)
        qsort(live_capture->objects, live_capture->object_count, sizeof *live_capture->objects, live_object_order);
    if (snapshot_render(live_capture)) {
        live_capture = NULL;
        live_submitted = true;
    } else cancel_capture(frame, "could not start renderer");
}

/* One "LiveMap area" line each time the stage, map area, layer or outcome
   changes, so a single visit to an area shows how far the capture got there. */
static struct { uint8_t stage, area, layer; const char *reason; bool valid; } area_status;

static void area_note(uint8_t stage, uint8_t area, uint8_t layer, const char *reason) {
    if (area_status.valid && area_status.stage == stage && area_status.area == area &&
        area_status.layer == layer && area_status.reason == reason) return;
    area_status.valid = true;
    area_status.stage = stage;
    area_status.area = area;
    area_status.layer = layer;
    area_status.reason = reason;
    if (!stage) return; /* title screen and loading: nothing to report */
    log_line("LiveMap area stage=%u area=%u layer=%u result=%s bounds=%d,%d..%d,%d explored_cells=%u override=%u",
             stage, area, layer, reason ? reason : "capture started",
             begin_bounds[0], begin_bounds[1], begin_bounds[2], begin_bounds[3],
             begin_explored, begin_override);
}

void terrain_region_frame(uint64_t frame) {
    if (!qualified) return;
    bool pressed = api->key_down(mod, "F7") > 0;
    if (pressed && !audit_pressed && snapshot_has_surface()) {
        audit_requested = true;
        log_line("LiveMap manual object audit requested");
    }
    audit_pressed = pressed;
    Scope scope;
    if (!get_scope(&scope)) {
        memset(begin_bounds, 0, sizeof begin_bounds);
        begin_explored = begin_override = 0;
        area_note(scope_stage, scope.area, scope.layer, scope_reason);
        if (last_scope.world) {
            cancel_capture(frame, "terrain scope lost");
            snapshot_invalidate();
            cancel_object_scan();
            dirty_scope(0, 0, 0);
            audit_requested = false;
            last_scope = (Scope){0};
            live_submitted = false;
        }
        stable_frames = 0;
        return;
    }
    if (!same_scope(&scope, &last_scope)) {
        cancel_capture(frame, "terrain scope changed");
        snapshot_invalidate();
        cancel_object_scan();
        dirty_scope(scope.map, scope.world, scope.layer);
        audit_requested = false;
        last_scope = scope;
        stable_frames = 0;
        live_submitted = false;
        next_attempt = frame;
    }
    if (atomic_load(&bulk_active)) {
        cancel_capture(frame, "native rebuild active");
        cancel_object_scan();
        stable_frames = 0;
        return;
    }
    if (stable_frames < STABLE_FRAMES) { ++stable_frames; return; }
    if (live_submitted) {
        if (snapshot_has_surface()) advance_object_update(&scope, frame);
        advance_patch(&scope, frame);
        advance_unread(&scope, frame);
        if (snapshot_has_surface()) step_object_scan(&scope, frame);
        return;
    }
    if (frame < next_attempt || !snapshot_can_render()) return;
    if (live_capture) { advance_live(&scope, frame); return; }
    bool began = begin_live(&scope);
    area_note(scope_stage, scope.area, scope.layer, began ? NULL : begin_reason);
    if (!began) {
        next_attempt = frame + 120;
        log_line("LiveMap readiness retry area=%u layer=%u: map bounds, exploration or object tables unavailable",
                 scope.area, scope.layer);
    }
}

int terrain_region_init(const MtHost *host, MtMod *self, uint64_t base) {
    api = host;
    mod = self;
    main_base = base;
    static const char *const points[] = {
        "region_bulk_begin", "region_bulk_end", "region_edit", "region_edit_consumed",
        "region_object_placed", "region_object_remove_enter", "region_object_remove_exit"
    };
    for (unsigned i = 0; i < sizeof points / sizeof points[0]; ++i) {
        int result = api->hook(mod, points[i], observe, (void *)(uintptr_t)i);
        if (result != MT_OK) return result;
    }
    qualified = word(base + G->map_records_fn) == 0x12001c28;
    log_line("LiveMap automatic capture %s", qualified ? "armed" : "unavailable on this host");
    return MT_OK;
}
