
/* SPDX-License-Identifier: MIT */
#include "atlas_io.h"
#include "map_worker.h"
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "snapshot.h"
#include "hud_filter.h"

enum { TEX_MAGIC = 0x00584554, CMD_MAGIC = 0x42444d43 };
static const MtHost *host;
static MtMod *self;
static uint64_t base;
enum MapVariant { FULL, HUD_4X, MAP_VARIANTS };
static struct {
    uint64_t owner, texture;
    uint32_t format;
    _Atomic uint64_t ready;
} destinations[MAP_VARIANTS];
enum GraphicsHost { GRAPHICS_UNKNOWN, POKOPIA_NATIVE, RECOMPIA };
static _Atomic uint64_t native_device, recompia_getproc;
static enum GraphicsHost graphics_host;
static uint64_t queue_finish;
static uint64_t texture_queries[8];

static int stopped;
static LiveAtlas atlas;
static MapWorker atlas_worker;
static bool atlas_started, atlas_failed;
static struct { uint8_t *bytes; size_t size; unsigned tiles, sprites; bool saved; uint64_t elapsed_ms; } atlas_job;
static unsigned generation, uploading_generation;
static _Atomic uint64_t ready_geometry;
static uint64_t upload_start, eligible_frame;
static MapWorker worker;
static struct {
    LiveMap *map;
    LiveSurface *surface;
    LiveImage image;
    LiveRectangle reduced;
    unsigned generation;
    uint64_t elapsed_ms;
    uint32_t format;  /* texture format known when the render started, or 0 */
    bool converted;   /* image and reduction already in the texture's colour encoding */
} job;
static LiveImage rendered;
static bool rendered_converted;
static LiveMap *active_map;
static LiveSurface *active_surface;
static LiveRectangle patch;
static int patch_cell;
static LiveRectangle reduced;
static HudFilter filter;
static uint8_t linear_rgb[256], *staging;
static uint64_t object_dirty[LIVE_CELL_WORDS];
static unsigned object_cursor;
static bool object_patch;

typedef struct {
    uint32_t magic, target, format, flags, samples, width, height, depth, levels;
} TextureInfo;

static void report(const char *msg) { host->log(self, MT_LOG_INFO, msg); }
static int load(uint64_t a, void *out, size_t n) {
    return a && a <= UINT64_MAX - n && host->mem_read(a, out, n) == MT_OK;
}
static uint64_t word(uint64_t address) {
    uint64_t result = 0;
    return load(address, &result, sizeof result) ? result : 0;
}
static uint64_t native_texture(uint64_t resource) {
    if (!resource) return 0;
    uint64_t backing = word(resource + 0x10);
    return backing ? word(backing + 0x18) : 0;
}
static int valid_colour(const TextureInfo *info) {
    return info->magic == TEX_MAGIC && (info->format == 0x25 || info->format == 0x38)
        && info->depth == 1 && info->levels == 1 && info->samples <= 1;
}
/* These relocations belong to the shared Pokopia 2.0.1 guest image.
   The host controls the token and the NVN object representation. */
enum Proc {
    POOL_DEFAULTS, POOL_DEVICE, POOL_STORAGE, POOL_FLAGS, POOL_INIT, POOL_FLUSH, POOL_ADDRESS,
    QUEUE_DEFAULTS, QUEUE_DEVICE, QUEUE_INIT, QUEUE_SUBMIT, QUEUE_FLUSH,
    CMD_INIT, CMD_MEMORY, CMD_BEGIN, CMD_END, CMD_COPY, CMD_FENCE, SYNC_INIT, SYNC_WAIT, PROC_COUNT
};
static const struct { uint32_t got, slot; } procedures[PROC_COUNT] = {
    [POOL_DEFAULTS] = {0x34a6ab0, 0x36cc268}, [POOL_DEVICE] = {0x34a6aa8, 0x36cc260},
    [POOL_STORAGE] = {0x34a6ab8, 0x36cc270}, [POOL_FLAGS] = {0x34a6ac0, 0x36cc278},
    [POOL_INIT] = {0x34a6ae8, 0x36cc2a0}, [POOL_FLUSH] = {0x34a6b08, 0x36cc2c0},
    [POOL_ADDRESS] = {0x34a6b18, 0x36cc2d0}, [QUEUE_DEFAULTS] = {0x34a67f0, 0x36cbfa8},
    [QUEUE_DEVICE] = {0x34a67e8, 0x36cbfa0}, [QUEUE_INIT] = {0x34a68a0, 0x36cc058},
    [QUEUE_SUBMIT] = {0x34a68b8, 0x36cc070}, [QUEUE_FLUSH] = {0x34a68c0, 0x36cc078},
    [CMD_INIT] = {0x34a63c0, 0x36ccaa0}, [CMD_MEMORY] = {0x34a63f0, 0x36ccad8},
    [CMD_BEGIN] = {0x34a6400, 0x36ccb20}, [CMD_END] = {0x34a6408, 0x36ccb28},
    [CMD_COPY] = {0x34a6578, 0x36cce20}, [CMD_FENCE] = {0x34a7498, 0x36ccf08},
    [SYNC_INIT] = {0x34a7548, 0x36ccff0}, [SYNC_WAIT] = {0x34a7568, 0x36cd010},
};


enum { PAGE_BYTES = 4096, BAND_ROWS = 256, BAND_BYTES = SNAPSHOT_WIDTH * BAND_ROWS * 4,
       POOL_SIZE = BAND_BYTES + PAGE_BYTES, ARENA_BYTES = POOL_SIZE + 4 * PAGE_BYTES,
       SYNC_MAGIC = 0x434e5953, DEVICE_MAGIC = 0x00564544,
       POOL_MAGIC = 0x4c4f4f50, QUEUE_MAGIC = 0x55455551 };
_Static_assert(BAND_BYTES % PAGE_BYTES == 0 && SNAPSHOT_HEIGHT % BAND_ROWS == 0,
               "Capture bands must fit whole pages");
static struct {
    uint64_t entry[PROC_COUNT];
    uint64_t pool, queue, cmd, sync, args, data, gpu_address;
    uint64_t submitted_frame;
    unsigned row, rows, variant;
    int pending;
} upload;

typedef struct {
    int32_t x, y, z, width, height, depth;
    uint64_t handle;
} CopyArguments;

typedef struct {
    uint32_t magic, fenced;
    uint64_t fence;
} SyncState;
static int call_nvn(uint64_t entry, unsigned proc, uint64_t *result,
               uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    MtCall args = {0};
    args.x[0] = x0; args.x[1] = x1; args.x[2] = x2; args.x[3] = x3; args.x[4] = x4;
    int status = host->call_guest(entry, &args);
    if (status != MT_OK) {
        char line[160];
        snprintf(line, sizeof line, "SnapshotMap upload call failed procedure=%u status=%d", (unsigned)proc, status);
        host->log(self, MT_LOG_WARN, line);
        return 0;
    }
    if (result) *result = args.x[0];
    return 1;
}

static int nvn(enum Proc proc, uint64_t *result,
               uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    return call_nvn(upload.entry[proc], proc, result, x0, x1, x2, x3, x4);
}

static enum GraphicsHost token_host(uint64_t value) {
    if (value & 15) return GRAPHICS_UNKNOWN;
    if (value > UINT64_C(0x70fff00000) && value < UINT64_C(0x7100000000)) return POKOPIA_NATIVE;
    if (value >= UINT64_C(0x7f00000000) && value < UINT64_C(0x7f01000000)) return RECOMPIA;
    return GRAPHICS_UNKNOWN;
}

static bool recompia_proc(uint32_t name, uint64_t *entry) {
    uint64_t device = atomic_load(&native_device), getproc = atomic_load(&recompia_getproc);
    return token_host(getproc) == RECOMPIA &&
           call_nvn(getproc, PROC_COUNT+10, entry, device, base+name, 0, 0, 0) &&
           token_host(*entry) == RECOMPIA;
}

static bool select_graphics_host(void) {
    enum GraphicsHost detected = GRAPHICS_UNKNOWN;
    for (unsigned i = 0; i < PROC_COUNT; ++i) {
        uint64_t slot = word(base + procedures[i].got);
        uint64_t value = slot == base + procedures[i].slot ? word(slot) : 0;
        enum GraphicsHost current = token_host(value);
        if (!current || (detected && current != detected)) {
            char line[160];
            snprintf(line, sizeof line, "LiveMap upload rejected unresolved or mixed NVN procedure=%u", i);
            host->log(self, MT_LOG_WARN, line);
            return false;
        }
        detected = current;
        upload.entry[i] = value;
    }
    if (detected == RECOMPIA) {
        /* Exact guest names in the 2.0.1 image, in TextureInfo query order. */
        const uint32_t names[] = {0x27a5381, 0x27703bf, 0x279371d, 0x2778ba7,
                                  0x27703d8, 0x27703f0, 0x27cbe2a, 0x27e9b0f};
        if (!recompia_proc(0x27704ec, &queue_finish)) return false;
        for (unsigned i = 0; i < sizeof names / sizeof *names; ++i)
            if (!recompia_proc(names[i], &texture_queries[i])) return false;
    }
    graphics_host = detected;
    report(detected == RECOMPIA ? "LiveMap graphics backend=Recompia private queue finish" :
                                  "LiveMap graphics backend=Pokopia Native nonblocking fence");
    return true;
}

static bool valid_nvn_object(uint64_t object, uint32_t native_magic) {
    if (graphics_host == RECOMPIA) return word(object) != 0;
    uint32_t magic;
    return load(object, &magic, sizeof magic) && magic == native_magic;
}


static int setup_copy(void) {
    uint32_t magic = 0;
    uint64_t device = atomic_load(&native_device);
    if (!device || (graphics_host == POKOPIA_NATIVE &&
        (!load(device, &magic, sizeof magic) || magic != DEVICE_MAGIC))) return 0;

    /* Stage owned guest bytes and keep the SDK objects outside that range. */
    uint64_t tag = word(base + 0x34aa6a0);
    uint8_t tag_byte;
    if (!load(tag, &tag_byte, 1)) return 0;
    MtCall alloc = {0};
    alloc.x[0] = ARENA_BYTES;
    alloc.x[1] = tag;
    if (host->call_guest(base + 0x2747930, &alloc) != MT_OK || !alloc.x[0] ||
        alloc.x[0] > UINT64_MAX - ARENA_BYTES) return 0;
    uint64_t aligned = (alloc.x[0] + PAGE_BYTES - 1) & ~(uint64_t)(PAGE_BYTES - 1);
    upload.pool = aligned;
    upload.queue = aligned + 0x400;
    upload.cmd = aligned + 0x800;
    upload.sync = aligned + 0xc00;
    upload.args = aligned + 0x1000;
    upload.data = aligned + 0x2000;
    uint64_t pool_builder = aligned + 0x1400;
    uint64_t queue_builder = graphics_host == RECOMPIA ? aligned + 0x1800 : pool_builder;
    uint64_t success = 0;
    static const uint8_t zero[2 * PAGE_BYTES];
    if (graphics_host == RECOMPIA && host->mem_write(aligned, zero, sizeof zero) != MT_OK) return 0;

    if (!nvn(POOL_DEFAULTS, NULL, pool_builder, 0, 0, 0, 0) ||
        !nvn(POOL_DEVICE, NULL, pool_builder, device, 0, 0, 0) ||
        !nvn(POOL_STORAGE, NULL, pool_builder, upload.data, POOL_SIZE, 0, 0) ||
        !nvn(POOL_FLAGS, NULL, pool_builder, 0x22, 0, 0, 0) ||
        !nvn(POOL_INIT, &success, upload.pool, pool_builder, 0, 0, 0) || !((uint8_t)success) ||
        !valid_nvn_object(upload.pool, POOL_MAGIC) ||
        !nvn(POOL_ADDRESS, &upload.gpu_address, upload.pool, 0, 0, 0, 0) ||
        !upload.gpu_address || (graphics_host == POKOPIA_NATIVE && upload.gpu_address != upload.data) ||
        !nvn(QUEUE_DEFAULTS, NULL, queue_builder, 0, 0, 0, 0) ||
        !nvn(QUEUE_DEVICE, NULL, queue_builder, device, 0, 0, 0) ||
        !nvn(QUEUE_INIT, &success, upload.queue, queue_builder, 0, 0, 0) || !((uint8_t)success) ||
        !valid_nvn_object(upload.queue, QUEUE_MAGIC) ||
        !nvn(CMD_INIT, &success, upload.cmd, device, 0, 0, 0) || !((uint8_t)success) ||
        !valid_nvn_object(upload.cmd, CMD_MAGIC)) return 0;

    report("SnapshotMap source pool and private queue initialized");
    return 1;
}


static void free_reduction(LiveRectangle *image) {
    free(image->rgba);
    *image = (LiveRectangle){0};
}

static void clear_ready_textures(void) {
    for (unsigned i = FULL; i < MAP_VARIANTS; ++i)
        atomic_store(&destinations[i].ready, 0);
}

static void stop(const char *message) {
    stopped = 1;
    free(rendered.rgba);
    rendered = (LiveImage){0};
    free(patch.rgba);
    patch = (LiveRectangle){0};
    free_reduction(&reduced);
    clear_ready_textures();
    host->log(self, MT_LOG_WARN, message);
}

enum { ATLAS_READ_LIMIT = 32 * 1024 * 1024 };

static void load_cached_atlas(void) {
    FILE *f = atlas_cache_read();
    if (!f) return;
    long size=!fseek(f,0,SEEK_END)?ftell(f):-1;
    if (size>0 && size<=ATLAS_READ_LIMIT && !fseek(f,0,SEEK_SET)) {
        uint8_t *bytes=malloc((size_t)size);
        if (!bytes || fread(bytes,1,(size_t)size,f)!=(size_t)size || !live_atlas_read(&atlas,bytes,(size_t)size))
            free(bytes);
    }
    fclose(f);
    if (atlas.file) report("LiveMap reused standalone atlas cache.");
}

static MAP_WORKER_TASK build_atlas_worker(void *arg) {
    (void)arg;
    uint64_t started = map_milliseconds();
    atlas_job.bytes=generate_game_atlas(NULL,&atlas_job.size,&atlas_job.tiles,&atlas_job.sprites);
    LiveAtlas check;
    if (atlas_job.bytes && live_atlas_read(&check,atlas_job.bytes,atlas_job.size))
        atlas_job.saved=atlas_cache_write(atlas_job.bytes,atlas_job.size);
    atlas_job.elapsed_ms = map_milliseconds() - started;
    return MAP_WORKER_RESULT;
}

static void advance_atlas(void) {
    if (!atlas_started) {
        atlas_started=true;
        if (!map_worker_start(&atlas_worker, build_atlas_worker, NULL)) {
            atlas_failed=true;
            report("LiveMap could not start the atlas worker.");
        } else report("LiveMap is building its atlas from local game files.");
        return;
    }
    if (!map_worker_collect(&atlas_worker)) return;
    if (!atlas_job.bytes || !live_atlas_read(&atlas,atlas_job.bytes,atlas_job.size)) {
        free(atlas_job.bytes);
        atlas_failed=true;
        report("LiveMap atlas generation failed: RomFS source or asset data was unavailable or unsupported.");
        return;
    }
    char line[180];
    snprintf(line,sizeof line,"LiveMap standalone atlas ready terrain_tiles=%u sprites=%u cache_written=%u build_ms=%llu",
             atlas_job.tiles,atlas_job.sprites,atlas_job.saved,
             (unsigned long long)atlas_job.elapsed_ms);
    report(line);
}

const char *snapshot_asset_status(void) {
    if (atlas.file) return NULL;
    return atlas_failed ? "Could not read the game artwork for the full map. Please send John the current game log." :
                          "Preparing map artwork from game files. The map will open when ready.";
}

static bool inspect_texture(uint64_t object, TextureInfo *info) {
    if (graphics_host == POKOPIA_NATIVE) return load(object, info, sizeof *info) && valid_colour(info);
    uint32_t *fields[] = {&info->target, &info->format, &info->flags, &info->samples,
                          &info->width, &info->height, &info->depth, &info->levels};
    if (!object || !word(object)) return false;
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; ++i) {
        uint64_t value;
        if (!call_nvn(texture_queries[i], PROC_COUNT+1+i, &value, object, 0, 0, 0, 0)) return false;
        *fields[i] = (uint32_t)value;
    }
    info->magic = TEX_MAGIC;
    return valid_colour(info);
}

static int allocate_texture(uint64_t original, unsigned variant) {
    unsigned side = variant == FULL ? SNAPSHOT_WIDTH : SNAPSHOT_WIDTH / HUD_BOX_SIZE;
    TextureInfo native, test;
    uint64_t mgr = word(base + 0x36d6f68);
    uint64_t original_tex = native_texture(original);
    if (!mgr || !inspect_texture(original_tex, &native) ||
        native.width != 1024 || native.height != 1024) return 0;
    MtCall args = {0};
    args.x[0] = mgr; args.x[1] = side; args.x[2] = side; args.x[3] = 1;
    if (host->call_guest(base + 0x1796810, &args) != MT_OK || !args.x[0] || args.x[0] == original)
        return 0;
    uint64_t candidate = args.x[0], candidate_texture = native_texture(candidate);
    if (!candidate_texture || candidate_texture == original_tex || word(candidate) != word(original) ||
        !inspect_texture(candidate_texture, &test) || test.format != native.format ||
        test.target != native.target || test.flags != native.flags ||
        test.width != side || test.height != side) return 0;
    for (unsigned i = FULL; i < MAP_VARIANTS; ++i)
        if (destinations[i].texture == candidate_texture) return 0;
    destinations[variant].owner = candidate;
    destinations[variant].texture = candidate_texture;
    destinations[variant].format = test.format;
    char line[180];
    snprintf(line, sizeof line, "LiveMap texture side=%u colour format=%#x convert_srgb_to_linear=%u",
             side, test.format, test.format == 0x25);
    report(line);
    return 1;
}

static void convert_pixels(uint8_t *pixels, size_t bytes) {
    for (size_t i = 0; i < bytes; i += 4)
        for (unsigned channel = 0; channel < 3; ++channel)
            pixels[i+channel] = linear_rgb[pixels[i+channel]];
}

static void stage_pixels(const uint8_t *source, unsigned width, unsigned height, uint32_t format,
                         bool converted) {
    size_t bytes = (size_t)width * height * 4;
    if (format == 0x25 && !converted) {
        for (size_t i = 0; i < bytes; i += 4) {
            for (unsigned channel = 0; channel < 3; ++channel)
                staging[i+channel] = linear_rgb[source[i+channel]];
            staging[i+3] = source[i+3];
        }
    } else memcpy(staging, source, bytes);

}

static LiveRectangle upload_source(void) {
    if (upload.variant == HUD_4X) return reduced;
    if (patch.rgba) return patch;
    return (LiveRectangle){rendered.rgba, 0, 0, SNAPSHOT_WIDTH, SNAPSHOT_HEIGHT};
}

static int submit_band(uint64_t f) {
    uint64_t texture = destinations[upload.variant].texture;
    LiveRectangle source = upload_source();
    if (!texture || native_texture(destinations[upload.variant].owner) != texture || !source.rgba) return 0;
    unsigned x = source.x, z = source.z, width = source.width, height = source.height;
    unsigned rows = BAND_BYTES / (width * 4);
    if (rows > height - upload.row) rows = height - upload.row;
    unsigned bytes = width * rows * 4;
    upload.rows = rows;
    stage_pixels(source.rgba + (size_t)upload.row * width * 4, width, rows,
                 destinations[upload.variant].format, !patch.rgba && rendered_converted);
    CopyArguments args = {(int32_t)x, (int32_t)(z+upload.row), 0, (int32_t)width, (int32_t)rows, 1, 0};
    uint64_t device = atomic_load(&native_device), handle = 0, ok = 0;
    if (host->mem_write(upload.data, staging, bytes) != MT_OK ||
        host->mem_write(upload.args, &args, sizeof args) != MT_OK ||
        !nvn(POOL_FLUSH, NULL, upload.pool, 0, bytes, 0, 0) ||
        (graphics_host == POKOPIA_NATIVE &&
         (!nvn(SYNC_INIT, &ok, upload.sync, device, 0, 0, 0) || !((uint8_t)ok))) ||
        !nvn(CMD_MEMORY, NULL, upload.cmd, upload.pool, BAND_BYTES, PAGE_BYTES, 0) ||
        !nvn(CMD_BEGIN, NULL, upload.cmd, 0, 0, 0, 0) ||
        !nvn(CMD_COPY, NULL, upload.cmd, upload.gpu_address, texture, 0, upload.args) ||
        (graphics_host == POKOPIA_NATIVE && !nvn(CMD_FENCE, NULL, upload.cmd, upload.sync, 0, 0, 0)) ||
        !nvn(CMD_END, &handle, upload.cmd, 0, 0, 0, 0) || !handle) return 0;

    if (graphics_host == POKOPIA_NATIVE) {
        if (handle < upload.data + BAND_BYTES || handle >= upload.data + POOL_SIZE) return 0;
        uint32_t copy_header[2], fence_header[2], end_header[2];
        if (!load(handle, copy_header, sizeof copy_header) || copy_header[0] != 31 ||
            copy_header[1] < 72 || copy_header[1] > 512 || (copy_header[1] & 7) ||
            word(handle + 8) != upload.data ||
            !load(handle + copy_header[1], fence_header, sizeof fence_header) ||
            fence_header[0] != 42 || fence_header[1] != 16 ||
            word(handle + copy_header[1] + 8) != upload.sync ||
            !load(handle + copy_header[1] + 16, end_header, sizeof end_header) ||
            end_header[0] != 0 || end_header[1] != 8) return 0;
    }

    args.handle = handle;
    if (host->mem_write(upload.args, &args, sizeof args) != MT_OK ||
        !nvn(QUEUE_SUBMIT, NULL, upload.queue, 1, upload.args + 24, 0, 0)) return 0;
    upload.submitted_frame = f;
    upload.pending = 1;
    return nvn(QUEUE_FLUSH, NULL, upload.queue, 0, 0, 0, 0);
}

static MAP_WORKER_TASK render_worker(void *arg) {
    LiveMap *map = arg;
    uint64_t started = map_milliseconds();
    job.surface = live_surface_build(map, &atlas, &job.image);
    if (job.surface) {
        const LiveRectangle source = {job.image.rgba, 0, 0, SNAPSHOT_WIDTH, SNAPSHOT_HEIGHT};
        hud_reduce(&filter, &source, &job.reduced);
        /* Convert here rather than per upload band on the game's frame. The texture
           format is only known once a texture exists, so the first render of a session
           is still converted while staging. */
        if (job.format == 0x25) {
            convert_pixels(job.image.rgba, (size_t)SNAPSHOT_WIDTH * SNAPSHOT_HEIGHT * 4);
            if (job.reduced.rgba) convert_pixels(job.reduced.rgba, (size_t)job.reduced.width * job.reduced.height * 4);
            job.converted = true;
        }
    }
    /* The reduced chunk columns stay with the map: later redraws need them. */
    job.elapsed_ms = map_milliseconds() - started;
    return MAP_WORKER_RESULT;
}

unsigned snapshot_generation(void) { return generation; }

bool snapshot_can_render(void) {
    return atlas.file && !stopped && !map_worker_active(&worker) && !rendered.rgba && !patch.rgba && !upload.pending;
}

bool snapshot_render(LiveMap *map) {
    if (!snapshot_can_render() || map->generation != generation) return false;
    job.generation = map->generation;
    job.map = map;
    job.format = destinations[FULL].format;
    job.converted = false;
    return map_worker_start(&worker, render_worker, map);
}

void snapshot_invalidate(void) {
    ++generation;
    memset(object_dirty, 0, sizeof object_dirty);
    object_cursor = 0;
    clear_ready_textures();
    live_surface_free(active_surface);
    live_map_free(active_map);
    active_surface = NULL;
    active_map = NULL;
    if (!upload.pending) {
        free(rendered.rgba);
        rendered = (LiveImage){0};
        free_reduction(&reduced);
    }
    eligible_frame = UINT64_MAX;
}

static void collect_image(uint64_t f) {
    if (!map_worker_collect(&worker)) return;
    if (generation == job.generation && !stopped && !job.image.rgba) {
        stop("LiveMap renderer failed to allocate or validate the captured image.");
    } else if (generation == job.generation && !stopped) {
        active_map = job.map;
        active_surface = job.surface;
        job.map = NULL;
        job.surface = NULL;
        rendered = job.image;
        rendered_converted = job.converted;
        reduced = job.reduced;
        job.reduced = (LiveRectangle){0};
        char line[230];
        snprintf(line, sizeof line, "LiveMap render complete generation=%u scale=%u objects=%u buried=%u render_ms=%llu",
                 generation, rendered.scale, rendered.objects_drawn, rendered.buried, (unsigned long long)job.elapsed_ms);
        report(line);
        eligible_frame = f + 2;
    } else {
        free(job.image.rgba);
        report("LiveMap discarded rendered pixels after terrain scope changed.");
    }
    free_reduction(&job.reduced);
    live_surface_free(job.surface);
    live_map_free(job.map);
    job.surface = NULL;
    job.map = NULL;
    job.image = (LiveImage){0};
}

static void start_object_patch(uint64_t frame);

static bool advance_variant(void) {
    if (upload.variant != FULL || !reduced.rgba) return false;
    upload.variant = HUD_4X;
    upload.row = 0;
    return true;
}

static void finish_upload(uint64_t frame) {
    if (patch.rgba) {
        char line[220];
        snprintf(line, sizeof line, "LiveMap %s patch complete cell=%d,%d rect=%u,%u %ux%u bytes=%u frames=%llu",
                 object_patch ? "object" : "terrain", patch_cell % 256, patch_cell / 256,
                 patch.x, patch.z, patch.width, patch.height,
                 patch.width * patch.height * 4, (unsigned long long)(frame - upload_start));
        report(line);
        free(patch.rgba);
        patch = (LiveRectangle){0};
    } else {
        MapTextureGeometry geometry = {
            {(unsigned)active_map->min_x, (unsigned)active_map->min_z},
            {(unsigned)active_map->max_x, (unsigned)active_map->max_z},
            rendered.scale
        };
        atomic_store(&ready_geometry, map_geometry_pack(&geometry));
        if (reduced.rgba) atomic_store(&destinations[HUD_4X].ready, destinations[HUD_4X].owner);
        atomic_store(&destinations[FULL].ready, destinations[FULL].owner);
        free(rendered.rgba);
        rendered = (LiveImage){0};
        char line[180];
        snprintf(line, sizeof line, "LiveMap upload complete generation=%u filtered_hud=%u frame_count=%llu",
                 generation, reduced.rgba != NULL,
                 (unsigned long long)(frame - upload_start));
        report(line);
    }
    free_reduction(&reduced);
}

void snapshot_tick(uint64_t f) {
    if (!atlas.file && !stopped) advance_atlas();
    collect_image(f);
    if (stopped) return;
    if (!upload.pending) { start_object_patch(f); return; }
    bool completed = false;
    if (graphics_host == RECOMPIA) {
        /* Recompia owns the recorded command list in host memory. Use the
           SDK queue completion boundary before reusing guest staging. */
        if (!call_nvn(queue_finish, PROC_COUNT, NULL, upload.queue, 0, 0, 0, 0)) {
            stop("LiveMap Recompia private queue finish failed.");
            return;
        }
        completed = true;
    } else {
        SyncState before, after;
        if (load(upload.sync, &before, sizeof before) &&
            before.magic == SYNC_MAGIC && before.fenced && before.fence) {
            uint64_t result = 2;
            if (!nvn(SYNC_WAIT, &result, upload.sync, 0, 0, 0, 0)) {
                stop("LiveMap wait call failed. Guest staging retained for this run.");
                return;
            }
            completed = (result == 0 || result == 1) &&
                load(upload.sync, &after, sizeof after) && before.fence == after.fence && before.fenced == after.fenced;
        }
    }
    if (completed) {
        upload.pending = 0;
        upload.row += upload.rows;
        if (uploading_generation != generation) {
            free(rendered.rgba);
            rendered = (LiveImage){0};
            free(patch.rgba);
            patch = (LiveRectangle){0};
            free_reduction(&reduced);
            report("LiveMap discarded upload after terrain scope changed.");
        } else if (upload.row == upload_source().height && !advance_variant()) {
            finish_upload(f);
        } else if (!submit_band(f)) {
            stop("LiveMap band recording failed. Guest staging retained for this run.");
        }
        return;
    }
    if (f - upload.submitted_frame >= 300)
        stop("LiveMap upload fence timed out. Guest staging retained for this run.");
}

void snapshot_start(uint64_t original, uint64_t frame) {
    if (stopped || upload.pending || frame < eligible_frame || !rendered.rgba ||
        !original || !atomic_load(&native_device)) return;
    if (graphics_host == GRAPHICS_UNKNOWN && !select_graphics_host()) {
        stop("LiveMap could not resolve the NVN calls for this host.");
        return;
    }
    if (!destinations[FULL].owner && !allocate_texture(original, FULL)) {
        stop("LiveMap native 4096x4096 texture allocation failed."); return;
    }
    if (reduced.rgba && !destinations[HUD_4X].owner && !allocate_texture(original, HUD_4X)) {
        free_reduction(&reduced);
        host->log(self, MT_LOG_WARN, "LiveMap could not allocate the filtered HUD texture; using native HUD terrain.");
    }
    if (!staging) staging = malloc(BAND_BYTES);
    if (!staging) { stop("LiveMap upload staging allocation failed."); return; }
    if (!upload.pool && !setup_copy()) { stop("LiveMap could not initialize the private upload queue."); return; }
    upload.variant = FULL;
    upload.row = 0;
    upload_start = frame;
    uploading_generation = generation;
    if (!submit_band(frame)) { stop("LiveMap could not submit the first upload band."); return; }
    report("LiveMap uploading captured terrain and available HUD reductions.");
}

bool snapshot_columns_read(const uint8_t *raw, unsigned ceiling, LiveColumns *columns) {
    if (!atlas.file) return false;
    live_columns_read(&atlas, raw, ceiling, UINT16_MAX, columns);
    return true;
}

bool snapshot_can_patch(void) {
    return active_surface && snapshot_can_render() && snapshot_texture() != 0;
}

bool snapshot_chunk_visible(unsigned chunk) {
    return active_map && chunk < LIVE_CHUNKS && active_map->chunks[chunk].visible != 0;
}

bool snapshot_cell_visible(unsigned cell) {
    if (!active_map || cell >= 65536) return false;
    unsigned x = cell % 256, z = cell / 256;
    return (active_map->chunks[z/4*64+x/4].visible & (1u << (z%4*4+x%4))) != 0;
}

static bool start_patch_upload(unsigned cell, bool is_object, uint64_t frame) {
    if (atomic_load(&destinations[HUD_4X].ready) && !hud_reduce(&filter, &patch, &reduced)) {
        atomic_store(&destinations[HUD_4X].ready, 0);
        host->log(self, MT_LOG_WARN, "LiveMap could not filter an edit; using native HUD terrain.");
    }
    patch_cell = (int)cell;
    object_patch = is_object;
    upload.variant = FULL;
    upload.row = 0;
    uploading_generation = generation;
    upload_start = frame;
    return submit_band(frame);
}

bool snapshot_patch(unsigned cell, const uint8_t *blocks, uint64_t frame) {
    if (!snapshot_can_patch() || !snapshot_cell_visible(cell)) return false;
    if (!live_surface_patch(active_surface, (int)(cell%256)*8, (int)(cell/256)*8, blocks, &patch)) return false;
    if (!patch.rgba) return true;
    if (!start_patch_upload(cell, false, frame)) {
        stop("LiveMap patch submission failed. Guest staging retained for this run.");
        return false;
    }
    object_dirty[cell/64] &= ~(UINT64_C(1) << (cell%64));
    return true;
}

bool snapshot_has_surface(void) {
    return active_surface && !stopped && snapshot_texture() != 0;
}

bool snapshot_replace_objects(LiveObject **objects, size_t count, unsigned *changes) {
    if (!snapshot_has_surface()) return false;
    bool ok = live_surface_replace_objects(active_surface, *objects, count, object_dirty, changes);
    if (ok && *changes) *objects = NULL; /* Renderer now owns this vector. */
    return ok;
}

static unsigned object_chunk(const LiveObject *object) {
    return (unsigned)object->z/32*64 + (unsigned)object->x/32;
}

bool snapshot_replace_chunk(unsigned chunk, const LiveObject *local, size_t count, unsigned *changes) {
    if (!snapshot_has_surface()) return false;
    LiveMap *map = active_map;
    size_t capacity = map->object_count + count;
    LiveObject *combined = malloc((capacity ? capacity : 1) * sizeof *combined);
    if (!combined) return false;
    size_t i = 0, j = 0, used = 0;
    /* The untouched entries stay in record order. If a record is reused in
       another chunk, keep its newly read position and also dirty its old stamp. */
    while (i < map->object_count || j < count) {
        const LiveObject *old = i < map->object_count ? &map->objects[i] : NULL;
        const LiveObject *current = j < count ? &local[j] : NULL;
        if (current && (!old || current->record <= old->record)) {
            combined[used++] = *current;
            ++j;
            if (old && old->record == current->record) ++i;
        } else {
            if (object_chunk(old) != chunk) combined[used++] = *old;
            ++i;
        }
    }
    bool ok = snapshot_replace_objects(&combined, used, changes);
    free(combined);
    return ok;
}

static void start_object_patch(uint64_t frame) {
    if (!snapshot_can_patch()) return;
    unsigned slot = object_cursor;
    while (!object_dirty[slot]) {
        slot = (slot+1) % LIVE_CELL_WORDS;
        if (slot == object_cursor) return;
    }
    unsigned cell = slot*64 + __builtin_ctzll(object_dirty[slot]);
    /* Redraw every dirty cell of this cell's chunk (4x4 cells) as one rectangle. */
    unsigned gx = cell % 256 / 4 * 4, gz = cell / 256 / 4 * 4;
    unsigned x0 = 255, z0 = 255, x1 = 0, z1 = 0;
    for (unsigned z = gz; z < gz + 4; ++z)
        for (unsigned x = gx; x < gx + 4; ++x) {
            unsigned c = z * 256 + x;
            if (!(object_dirty[c/64] >> (c%64) & 1) || !snapshot_cell_visible(c)) continue;
            if (x < x0) x0 = x;
            if (z < z0) z0 = z;
            if (x > x1) x1 = x;
            if (z > z1) z1 = z;
        }
    if (x0 > x1 && !live_surface_redraw_cell(active_surface, cell, &patch)) return;
    if (x0 <= x1 && !live_surface_redraw_cells(active_surface, x0, z0, x1, z1, &patch)) return;
    if (x0 > x1) object_dirty[slot] &= object_dirty[slot] - 1;
    else
        for (unsigned z = z0; z <= z1; ++z)
            for (unsigned x = x0; x <= x1; ++x) {
                unsigned c = z * 256 + x;
                object_dirty[c/64] &= ~(UINT64_C(1) << (c%64));
            }
    object_cursor = (slot+1) % LIVE_CELL_WORDS;
    if (!patch.rgba) return;
    if (!start_patch_upload(cell, true, frame))
        stop("LiveMap object patch submission failed. Guest staging retained for this run.");
}

uint64_t snapshot_texture(void) { return atomic_load(&destinations[FULL].ready); }

uint64_t snapshot_hud_texture(void) {
    return snapshot_texture() ? atomic_load(&destinations[HUD_4X].ready) : 0;
}
bool snapshot_geometry(MapTextureGeometry *geometry) {
    if (!snapshot_texture()) return false;
    *geometry = map_geometry_unpack(atomic_load(&ready_geometry));
    return geometry->pixels_per_block && snapshot_texture();
}
float snapshot_span(void) {
    MapTextureGeometry geometry;
    if (!snapshot_geometry(&geometry)) return 1.0f;
    unsigned width = geometry.max[0] - geometry.min[0];
    unsigned height = geometry.max[1] - geometry.min[1];
    return (float)((width > height ? width : height) * geometry.pixels_per_block) / LIVE_SIDE;
}

static int recompia_device_hook(MtHookCtx *ctx, void *user) {
    (void)user;
    uint64_t getproc = host->reg_get(ctx, 19);
    uint64_t device = host->reg_get(ctx, 0);
    if (token_host(getproc) == RECOMPIA && device && word(device)) {
        atomic_store(&recompia_getproc, getproc);
        atomic_store(&native_device, device);
    }
    return MT_CONTINUE;
}

static int device_hook(MtHookCtx *ctx, void *user) {
    (void)user;
    if (atomic_load(&native_device)) return MT_CONTINUE;
    uint64_t cmd = host->reg_get(ctx, 0);
    uint32_t magic;
    if (!load(cmd, &magic, sizeof magic) || magic != CMD_MAGIC) return MT_CONTINUE;
    uint64_t device = word(cmd + 0x38);
    if (load(device, &magic, sizeof magic) && magic == DEVICE_MAGIC)
        atomic_store(&native_device, device);
    return MT_CONTINUE;
}

int snapshot_init(const MtHost *h, MtMod *mod, uint64_t main_base) {
    if (main_base != UINT64_C(0x7100000000) || !MT_HOST_HAS(h, key_down) ||
        !h->key_down) return MT_ERR_VERSION;
    host = h;
    self = mod;
    base = main_base;
    hud_filter_init(&filter);
    for (unsigned i = 0; i < 256; ++i)
        linear_rgb[i] = (uint8_t)((filter.linear[i] + 128u) / 257u);
    load_cached_atlas();
    int result = h->hook(mod, "snapshot_device", device_hook, NULL);
    if (result != MT_OK) return result;
    return h->hook(mod, "snapshot_recompia_device", recompia_device_hook, NULL);
}
