#include "live_render.h"
#include "atlas_sampling.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { TILE_SIDE = 16, ICON_SIDE = 24, IDS = 2048, PART_BYTES = 8, PIXEL = 4,
       TILE_BYTES = TILE_SIDE * TILE_SIDE * PIXEL, ICON_BYTES = ICON_SIDE * ICON_SIDE * PIXEL,
       ATLAS_FIXED = 8 + IDS + IDS * TILE_BYTES + LIVE_CHUNKS * PART_BYTES };

typedef struct {
    uint16_t block, liquid;
    uint8_t floor, top, exposed;
} Column;

typedef struct {
    unsigned sprite, item, width, height, depth;
    bool connects;
    unsigned border; /* 0, or 16 + family * 3 + piece */
    bool top;        /* sprite is a top view that fills the footprint, turned with the piece */
} Part;

/* What stands in a map cell for the connection test: variation + 1 and its Y range. */
typedef struct {
    uint16_t variation;
    uint8_t y, top;
} Link;

typedef struct {
    int x, z, w, d;
    int left, top, size;
    Part part;
    bool valid, shown;
} ObjectDraw;

struct LiveSurface {
    LiveMap *map;
    const LiveAtlas *atlas;
    LiveRectangle target;
    Column *columns;
    Link *links;
    ObjectDraw *objects;
    unsigned scale;
    int pixel_x, pixel_z;
};
typedef LiveSurface Raster;

static unsigned max(unsigned a, unsigned b) { return a > b ? a : b; }
static int min_i(int a, int b) { return a < b ? a : b; }
static int max_i(int a, int b) { return a > b ? a : b; }
static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }

bool live_atlas_read(LiveAtlas *atlas, uint8_t *data, size_t size) {
    if (size < ATLAS_FIXED || memcmp(data, "LMA1", 4) || data[6] || data[7]) return false;
    unsigned count = le16(data + 4);
    if (size != ATLAS_FIXED + (size_t)count * ICON_BYTES) return false;
    *atlas = (LiveAtlas){data, data + 8, data + 8 + IDS,
                         data + 8 + IDS + IDS * TILE_BYTES, data + ATLAS_FIXED, count};
    return true;
}

void live_map_free(LiveMap *map) {
    if (!map) return;
    for (unsigned i = 0; i < LIVE_CHUNKS; ++i) free(map->chunks[i].columns);
    free(map->objects);
    free(map);
}

static Part lookup(const LiveAtlas *atlas, unsigned variant) {
    const uint8_t *p = atlas->parts + variant * PART_BYTES;
    return (Part){le16(p), le16(p + 2), max(p[4], 1), max(p[5], 1), max(p[6], 1), p[7] == 1, p[7] >= 16 && p[7] < 25 ? p[7] : 0,
                  p[7] == ATLAS_PART_TOP_VIEW};
}

static void footprint(const LiveObject *o, const Part *p, int *x, int *z, int *w, int *d) {
    *x = o->x; *z = o->z;
    *w = (o->rotation & 1) ? p->depth : p->width;
    *d = (o->rotation & 1) ? p->width : p->depth;
    if (o->rotation == 1 || o->rotation == 2) *x -= *w - 1;
    if (o->rotation <= 1) *z -= *d - 1;
}

static Column *at(const Raster *r, int x, int z) {
    unsigned lx = (unsigned)(x - r->map->x), lz = (unsigned)(z - r->map->z);
    return lx < r->map->side && lz < r->map->side ? &r->columns[(size_t)lz * r->map->side + lx] : NULL;
}

void live_columns_read(const LiveAtlas *atlas, const uint8_t *raw, unsigned ceiling, unsigned region,
                       LiveColumns *columns) {
    if (ceiling > 128) ceiling = 128;
    for (unsigned k = 0; k < LIVE_PLANE; ++k) {
        unsigned x = k % 32, z = k / 32;
        if (!(region & (1u << (z / 8 * 4 + x / 8)))) continue;
        unsigned block = 0, liquid = 0, floor = 0, top = 0;
        uint64_t solid[2] = {0};
        for (unsigned q = ceiling; q; --q) {
            unsigned y = q - 1;
            unsigned id = le16(raw + (y * LIVE_PLANE + k) * 3) & 2047;
            if (!id || id >= ATLAS_OBJECT_REFERENCE) continue;
            const unsigned kind = atlas->kind[id];
            if (kind < ATLAS_KIND_LIQUID) solid[y / 64] |= UINT64_C(1) << (y % 64);
            if (block || !kind) continue; /* Below the ground only solid bits are kept. */
            if (kind >= ATLAS_KIND_LIQUID) {
                if (!liquid) { liquid = id; top = y; }
            } else {
                block = id;
                floor = y;
            }
        }
        columns->block[k] = (uint16_t)block; columns->liquid[k] = (uint16_t)liquid;
        columns->floor[k] = (uint8_t)floor; columns->top[k] = (uint8_t)top;
        columns->solid[k][0] = solid[0]; columns->solid[k][1] = solid[1];
    }
}

static void scan_chunk(const Raster *r, unsigned ci, unsigned region) {
    const LiveChunk *chunk = &r->map->chunks[ci];
    const LiveColumns *s = chunk->columns;
    if (!s) return;
    int x0 = (ci % 64) * LIVE_PATCH, z0 = (ci / 64) * LIVE_PATCH;
    for (unsigned k = 0; k < LIVE_PLANE; ++k) {
        unsigned x = k % 32, z = k / 32;
        if (!(chunk->visible & region & (1u << (z / 8 * 4 + x / 8)))) continue;
        Column *c = at(r, x0 + (int)x, z0 + (int)z);
        if (!c) continue;
        *c = (Column){.block = s->block[k], .liquid = s->liquid[k], .floor = s->floor[k],
                      .top = s->top[k], .exposed = 1};
    }
}

static uint8_t *pixel_at(const Raster *r, int x, int z) {
    return r->target.rgba + ((size_t)(z - (int)r->target.z) * r->target.width + (unsigned)(x - (int)r->target.x)) * PIXEL;
}
static int px(const Raster *r, int x) { return r->pixel_x + (x - r->map->min_x) * (int)r->scale; }
static int pz(const Raster *r, int z) { return r->pixel_z + (z - r->map->min_z) * (int)r->scale; }

static int dry_height(const Raster *r, int x, int z, int fallback) {
    const Column *c = at(r, x, z);
    return c && c->exposed && c->block && !c->liquid ? c->floor : fallback;
}

static float terrain_light(const Raster *r, int x, int z, int height) {
    /* The selected playground preset. Fixed level-1 height anchors keep
       the appearance stable across edits, and match the original preview. */
    const int low = 32, median = 44, high = 59;
    const float light_x = .8660254f, light_z = -.5f; /* 60 degrees clockwise from north */
    int west = dry_height(r, x - 1, z, height), east = dry_height(r, x + 1, z, height);
    int north = dry_height(r, x, z - 1, height), south = dry_height(r, x, z + 1, height);
    float slope = ((east - west) * light_x + (south - north) * light_z) / 2;
    float elevation = (float)(height - median) / (height < median ? median - low : high - median);
    return -.35f * tanhf(slope * .55f) + .20f * fmaxf(-1, fminf(1, elevation));
}

static uint8_t shade_channel(unsigned value, unsigned tone, unsigned opacity) {
    return (uint8_t)((value * (255 - opacity) + tone * opacity + 127) / 255);
}

static void paint_region(const Raster *r, int x0, int z0, int x1, int z1) {
    int samples[TILE_SIDE];
    for (unsigned i = 0; i < r->scale; ++i) samples[i] = (int)(i * TILE_SIDE / r->scale);
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            Column *c = at(r, x, z);
            if (!c || !c->exposed || !(c->block || c->liquid)) continue;
            bool lava = c->liquid && r->atlas->kind[c->liquid] == ATLAS_KIND_LIQUID + ATLAS_LIQUID_LAVA;
            unsigned depth = c->liquid && c->top >= c->floor ? c->top - c->floor : 0;
            unsigned base_depth = !c->block && c->liquid ? max(depth, 8) : depth;
            int deep = min_i((int)base_depth * 5, 65);
            float light = lava ? 0
                : c->liquid
                ? -.40f * (float)(!c->block ? 8 : min_i((int)depth, 10)) / 10
                : terrain_light(r, x, z, c->floor);
            unsigned tone = light > 0 ? 255 : 0;
            unsigned opacity = (unsigned)lroundf(255 * fabsf(light));
            const uint8_t *tile = r->atlas->tiles + c->block * TILE_BYTES;
            for (unsigned j = 0; j < r->scale; ++j) {
                int row = samples[j] * TILE_SIDE;
                uint8_t *pixel = pixel_at(r, px(r, x), pz(r, z) + (int)j);
                for (unsigned i = 0; i < r->scale; ++i, pixel += 4) {
                    if (lava) {
                        /* Lava: opaque orange with sparse bright glints, no depth shading. */
                        bool glow = ((x * 11 + z * 7 + (int)i / 3 + (int)j) & 7) == 0;
                        pixel[0] = glow ? 255 : 228;
                        pixel[1] = glow ? 176 : 98;
                        pixel[2] = glow ? 70 : 30;
                    } else if (c->liquid) {
                        int ripple = ((x * 11 + z * 7 + (int)i / 3 + (int)j) & 7) == 0 ? 5 : 0;
                        pixel[0] = 108 - deep + ripple;
                        pixel[1] = 184 - deep / 2 + ripple;
                        pixel[2] = 207 - deep / 4 + ripple;
                    } else {
                        int sample = (row + samples[i]) * 4;
                        memcpy(pixel, tile + sample, 3);
                    }
                    for (unsigned k = 0; k < 3; ++k)
                        pixel[k] = shade_channel(pixel[k], tone, opacity);
                }
            }
        }
}

static void blend(const Raster *r, int x, int z, const uint8_t source[4]) {
    if (!source[3] || (unsigned)(x - (int)r->target.x) >= r->target.width ||
        (unsigned)(z - (int)r->target.z) >= r->target.height || x < px(r, r->map->min_x) || x >= px(r, r->map->max_x) ||
        z < pz(r, r->map->min_z) || z >= pz(r, r->map->max_z)) return;
    Column *c = at(r, r->map->min_x + (x - r->pixel_x) / (int)r->scale,
                      r->map->min_z + (z - r->pixel_z) / (int)r->scale);
    if (!c || !c->exposed) return;
    uint8_t *p = pixel_at(r, x, z);
    for (unsigned i = 0; i < 3; ++i) p[i] = (p[i] * (255 - source[3]) + source[i] * source[3] + 127) / 255;
}

static bool overlap(int x, int z, int w, int d, int x0, int z0, int x1, int z1) {
    return x < x1 && z < z1 && x + w > x0 && z + d > z0;
}

static bool visible_object(const Raster *r, const LiveObject *o, const ObjectDraw *draw) {
    bool found_ground = false;
    for (int z = max_i(draw->z, r->map->min_z); z < min_i(draw->z + draw->d, r->map->max_z); ++z)
        for (int x = max_i(draw->x, r->map->min_x); x < min_i(draw->x + draw->w, r->map->max_x); ++x) {
            Column *c = at(r, x, z);
            if (c && c->block) {
                found_ground = true;
                if (c->floor <= o->y + draw->part.height - 1) return true;
            }
        }
    return !found_ground;
}

static ObjectDraw describe_object(const Raster *r, const LiveObject *o) {
    ObjectDraw draw = {0};
    if (o->variation >= LIVE_CHUNKS || o->y >= r->map->ceiling) return draw;
    Part p = draw.part = lookup(r->atlas, o->variation);
    draw.valid = true;
    footprint(o, &p, &draw.x, &draw.z, &draw.w, &draw.d);
    /* Icon spans the longer side of the footprint, at most four cells. */
    draw.size = (int)r->scale * min_i(4, max_i(1, max_i(draw.w, draw.d)));
    draw.left = px(r, draw.x) + ((int)r->scale * draw.w - draw.size) / 2;
    draw.top = pz(r, draw.z) + ((int)r->scale * draw.d - draw.size) / 2;
    draw.shown = visible_object(r, o, &draw);
    return draw;
}

/* Objects a connecting piece can link to besides its own variation (main+0x8efe30). */
static bool link_partner(unsigned variation) {
    return variation == 166 || variation == 1127 || variation == 3007;
}

static Link *link_at(const Raster *r, int x, int z) {
    Column *c = at(r, x, z);
    return c ? &r->links[c - r->columns] : NULL;
}

static bool marks_links(const LiveObject *o, const ObjectDraw *draw) {
    return draw->shown && (draw->part.connects || link_partner(o->variation));
}

/* Mark the object's footprint, limited to x0..x1, z0..z1 (exclusive ends). */
static void mark_links_in(const Raster *r, const LiveObject *o, const ObjectDraw *draw,
                          int x0, int z0, int x1, int z1) {
    if (!marks_links(o, draw)) return;
    Link mark = {(uint16_t)(o->variation + 1), o->y,
                 (uint8_t)min_i(255, o->y + (int)draw->part.height)};
    for (int z = max_i(draw->z, z0); z < min_i(draw->z + draw->d, z1); ++z)
        for (int x = max_i(draw->x, x0); x < min_i(draw->x + draw->w, x1); ++x) {
            Link *cell = link_at(r, x, z);
            if (cell) *cell = mark;
        }
}

static void mark_links(const Raster *r, const LiveObject *o, const ObjectDraw *draw) {
    mark_links_in(r, o, draw, INT_MIN, INT_MIN, INT_MAX, INT_MAX);
}

static bool solid_at(const LiveMap *map, int x, unsigned y, int z) {
    if ((unsigned)x >= 2048 || (unsigned)z >= 2048 || y >= map->ceiling || y >= 128) return false;
    const LiveChunk *chunk = &map->chunks[(unsigned)z / 32 * 64 + (unsigned)x / 32];
    if (!chunk->columns) return false;
    unsigned k = ((unsigned)z & 31) * 32 + ((unsigned)x & 31);
    return (chunk->columns->solid[k][y / 64] >> (y % 64)) & 1;
}

static bool links_toward(const Raster *r, const LiveObject *o, int x, int z) {
    unsigned own = o->variation;
    const Link *cell = link_at(r, x, z);
    if (cell && cell->variation && cell->y <= o->y && o->y < cell->top) {
        unsigned other = cell->variation - 1u;
        return other == own || other == 166 ||
               ((own == 1001 || own == 2343) && other == 1127) ||
               (own == 3197 && other == 3007);
    }
    if (own == 3199) return false;
    return solid_at(r->map, x, o->y, z);
}

static void fill_rect(const Raster *r, int x, int z, int w, int d, const uint8_t colour[4]) {
    for (int j = 0; j < d; ++j)
        for (int i = 0; i < w; ++i) blend(r, x + i, z + j, colour);
}

/* Border tiles: a strip on each raised side, or a square at the single's corner. */
static void draw_border(const Raster *r, const LiveObject *o, unsigned code) {
    static const uint8_t colours[3][4] = {{198, 88, 74, 255}, {168, 171, 176, 255}, {214, 146, 70, 255}};
    unsigned family = (code - 16) / 3, piece = (code - 16) % 3, side = o->rotation & 3;
    int s = (int)r->scale, b = max_i(2, (s + 1) / 3), x = px(r, o->x), z = pz(r, o->z);
    const uint8_t *c = colours[family];
    if (piece == 2) {
        /* Corner between side and side + 1: 0 NW, 1 SW, 2 SE, 3 NE. */
        int east = side >= 2, south = side == 1 || side == 2;
        fill_rect(r, east ? x + s - b : x, south ? z + s - b : z, b, b, c);
        return;
    }
    for (unsigned k = 0; k <= piece; ++k)
        switch ((side + k) & 3) {
            case 0: fill_rect(r, x, z, s, b, c); break;
            case 1: fill_rect(r, x, z, b, s, c); break;
            case 2: fill_rect(r, x, z + s - b, s, b, c); break;
            default: fill_rect(r, x + s - b, z, b, s, c); break;
        }
}

static void draw_piece(const Raster *r, const LiveObject *o) {
    static const uint8_t rail[4] = {128, 78, 42, 255}, post[4] = {185, 125, 68, 255};
    int s = (int)r->scale, t = max_i(2, (s + 2) / 4), half = s / 2;
    int cx = px(r, o->x) + half, cz = pz(r, o->z) + half, lane = cx - (t - 1) / 2, row = cz - (t - 1) / 2;
    if (links_toward(r, o, o->x - 1, o->z)) fill_rect(r, px(r, o->x), row, half + 1, t, rail);
    if (links_toward(r, o, o->x + 1, o->z)) fill_rect(r, cx, row, s - half, t, rail);
    if (links_toward(r, o, o->x, o->z - 1)) fill_rect(r, lane, pz(r, o->z), t, half + 1, rail);
    if (links_toward(r, o, o->x, o->z + 1)) fill_rect(r, lane, cz, t, s - half, rail);
    int side = (t / 2) * 2 + 1;
    fill_rect(r, cx - side / 2, cz - side / 2, side, side, post);
}

static void init_objects(Raster *r, LiveImage *image) {
    for (size_t i = 0; i < r->map->object_count; ++i) {
        const LiveObject *o = &r->map->objects[i];
        ObjectDraw *draw = &r->objects[i];
        *draw = describe_object(r, o);
        if (!draw->valid) continue;
        if (!draw->shown) { ++image->buried; continue; }
        mark_links(r, o, draw);
        if (draw->part.connects || draw->part.sprite < r->atlas->sprite_count) ++image->objects_drawn;
    }
}

static int compare_keys(const void *left, const void *right) {
    uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static bool touches_target(const Raster *r, const LiveObject *o, const ObjectDraw *draw,
                           int x0, int z0, int x1, int z1) {
    int s = (int)r->scale;
    if (draw->part.connects || draw->part.border)
        return overlap(px(r, o->x), pz(r, o->z), s, s, x0, z0, x1, z1);
    return draw->part.sprite < r->atlas->sprite_count &&
           overlap(draw->left, draw->top, draw->size, draw->size, x0, z0, x1, z1);
}

static void draw_object(const Raster *r, size_t i, int x0, int z0, int x1, int z1) {
    const ObjectDraw *draw = &r->objects[i];
    const LiveObject *o = &r->map->objects[i];
    Part p = draw->part;
    if (p.connects) {
        int s = (int)r->scale;
        if (overlap(px(r, o->x), pz(r, o->z), s, s, x0, z0, x1, z1)) draw_piece(r, o);
        return;
    }
    if (p.border) {
        int s = (int)r->scale;
        if (overlap(px(r, o->x), pz(r, o->z), s, s, x0, z0, x1, z1)) draw_border(r, o, p.border);
        return;
    }
    if (p.sprite >= r->atlas->sprite_count ||
        !overlap(draw->left, draw->top, draw->size, draw->size, x0, z0, x1, z1)) return;
    const uint8_t *icon = r->atlas->sprites + p.sprite * ICON_BYTES;
    uint8_t turned[ICON_BYTES];
    if (p.top && (o->rotation & 3)) {
        /* Quarter turns clockwise, one per rotation step. */
        for (unsigned y = 0; y < ICON_SIDE; ++y)
            for (unsigned x = 0; x < ICON_SIDE; ++x) {
                unsigned sx = x, sy = y;
                for (unsigned t = 0; t < (o->rotation & 3u); ++t) {
                    unsigned nx = sy, ny = ICON_SIDE - 1 - sx;
                    sx = nx; sy = ny;
                }
                memcpy(turned + (y * ICON_SIDE + x) * PIXEL, icon + (sy * ICON_SIDE + sx) * PIXEL, PIXEL);
            }
        icon = turned;
    }
    for (int j = max_i(0, z0-draw->top); j < min_i(draw->size, z1-draw->top); ++j)
        for (int k = max_i(0, x0-draw->left); k < min_i(draw->size, x1-draw->left); ++k) {
            unsigned size = (unsigned)draw->size;
            if (size < ICON_SIDE) {
                uint8_t filtered[4];
                sample_area(icon, ICON_SIDE, ICON_SIDE, ICON_SIDE, size, size,
                            (unsigned)k, (unsigned)j, filtered);
                blend(r, draw->left+k, draw->top+j, filtered);
            } else {
                unsigned sample = ((j * ICON_SIDE / size) * ICON_SIDE + k * ICON_SIDE / size) * 4;
                blend(r, draw->left+k, draw->top+j, icon+sample);
            }
        }
}

/* Lower objects first, so a piece built over another (a bridge over its supports)
   covers it. Same height: the save's object order, as before. */
static void draw_objects(const Raster *r) {
    int x0 = r->target.x, z0 = r->target.z;
    int x1 = x0 + (int)r->target.width, z1 = z0 + (int)r->target.height;
    size_t count = 0;
    uint64_t *keys = malloc((r->map->object_count ? r->map->object_count : 1) * sizeof *keys);
    for (size_t i = 0; i < r->map->object_count; ++i) {
        const ObjectDraw *draw = &r->objects[i];
        if (!draw->shown || !touches_target(r, &r->map->objects[i], draw, x0, z0, x1, z1)) continue;
        if (!keys) { draw_object(r, i, x0, z0, x1, z1); continue; }
        keys[count++] = (uint64_t)r->map->objects[i].y << 32 | (uint64_t)i;
    }
    if (!keys) return;
    qsort(keys, count, sizeof *keys, compare_keys);
    for (size_t k = 0; k < count; ++k) draw_object(r, (size_t)(keys[k] & 0xffffffffu), x0, z0, x1, z1);
    free(keys);
}

/* Sparkling Skylands (area 4) floats in the sky: where no block is drawn, show
   sky and clouds instead of the dark background. Area 4 is inferred: the
   Skylands worked when only areas 1-5 were captured, 1-3 are known, and 5 is
   the other area with a lower level (Bubbly Basin). The pattern depends only on the
   texture position, so redrawn patches line up with the rest of the map. It is
   evaluated once per 4x4 pixel group, which gives soft blocky clouds that suit
   the block art and keeps a full 4096x4096 fill cheap. */
enum { SKY_AREA = 4, CLOUD_GROUP = 4 };

static float cloud_lattice(int x, int z) {
    uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)z * 0xd8163841u;
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
    return (float)(h & 0xffff) / 65535.f;
}

static float cloud_value(int x, int z, int cell) {
    int cx = x / cell, cz = z / cell;
    float fx = (float)(x % cell) / (float)cell, fz = (float)(z % cell) / (float)cell;
    fx = fx * fx * (3 - 2 * fx); fz = fz * fz * (3 - 2 * fz);
    float top = cloud_lattice(cx, cz) + (cloud_lattice(cx + 1, cz) - cloud_lattice(cx, cz)) * fx;
    float bottom = cloud_lattice(cx, cz + 1) + (cloud_lattice(cx + 1, cz + 1) - cloud_lattice(cx, cz + 1)) * fx;
    return top + (bottom - top) * fz;
}

static void cloud_colour(int gx, int gz, uint8_t out[3]) {
    /* Coordinates are 4x4 pixel groups; the largest cell is about 12-19 blocks wide. */
    float n = .55f * cloud_value(gx, gz, 48) + .30f * cloud_value(gx + 977, gz + 331, 20) +
              .15f * cloud_value(gx + 113, gz + 719, 8);
    /* Deep sky with sparse, muted clouds, so the pale island terrain stays readable. */
    static const uint8_t steps[4][3] = {{58, 100, 156}, {76, 118, 172}, {100, 138, 188}, {126, 160, 204}};
    unsigned level = n < .56f ? 0 : n < .61f ? 1 : n < .66f ? 2 : 3;
    memcpy(out, steps[level], 3);
}

static void fill_background(const Raster *r) {
    const LiveRectangle *t = &r->target;
    bool sky = r->map->area == SKY_AREA;
    for (unsigned j = 0; j < t->height; ++j) {
        uint8_t colour[3] = {20, 26, 36};
        int last = -1;
        for (unsigned i = 0; i < t->width; ++i) {
            uint8_t *p = t->rgba + ((size_t)j * t->width + i) * 4;
            if (sky) {
                int gx = (int)((t->x + i) / CLOUD_GROUP), gz = (int)((t->z + j) / CLOUD_GROUP);
                if (gx != last) { cloud_colour(gx, gz, colour); last = gx; }
            }
            p[0] = colour[0]; p[1] = colour[1]; p[2] = colour[2]; p[3] = 255;
        }
    }
}

void live_surface_free(LiveSurface *surface) {
    if (!surface) return;
    free(surface->columns);
    free(surface->links);
    free(surface->objects);
    free(surface);
}

LiveSurface *live_surface_build(LiveMap *map, const LiveAtlas *atlas, LiveImage *image) {
    *image = (LiveImage){0};
    int w = map->max_x - map->min_x, d = map->max_z - map->min_z;
    if (w <= 0 || d <= 0 || w > 1024 || d > 1024 || !map->side || map->side > 1024 ||
        !map->ceiling || map->ceiling > 128) return NULL;
    Raster *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    size_t count = (size_t)map->side * map->side;
    r->map = map;
    r->atlas = atlas;
    r->scale = (unsigned)min_i(16, LIVE_SIDE / max_i(w,d));
    r->pixel_x = (LIVE_SIDE - w * (int)r->scale) / 2;
    r->pixel_z = (LIVE_SIDE - d * (int)r->scale) / 2;
    r->columns = calloc(count, sizeof *r->columns);
    r->links = calloc(count, sizeof *r->links);
    r->objects = calloc(map->object_count ? map->object_count : 1, sizeof *r->objects);
    image->rgba = malloc((size_t)LIVE_SIDE * LIVE_SIDE * 4);
    if (!r->columns || !r->links || !r->objects || !image->rgba) {
        free(image->rgba);
        image->rgba = NULL;
        live_surface_free(r);
        return NULL;
    }
    for (unsigned ci = 0; ci < LIVE_CHUNKS; ++ci)
        scan_chunk(r, ci, UINT16_MAX);
    r->target = (LiveRectangle){image->rgba, 0, 0, LIVE_SIDE, LIVE_SIDE};
    fill_background(r);
    paint_region(r, map->min_x, map->min_z, map->max_x, map->max_z);
    init_objects(r, image);
    draw_objects(r);
    image->extent = (unsigned)max_i(w,d) * r->scale;
    image->scale = r->scale;
    r->target = (LiveRectangle){0};
    return r;
}

bool live_render(LiveMap *map, const LiveAtlas *atlas, LiveImage *image) {
    LiveSurface *surface = live_surface_build(map, atlas, image);
    if (!surface) return false;
    live_surface_free(surface);
    return true;
}

bool live_surface_patch(LiveSurface *surface, int x, int z, const uint8_t *blocks,
                        LiveRectangle *rectangle) {
    *rectangle = (LiveRectangle){0};
    if ((unsigned)x >= 2048 || (unsigned)z >= 2048 || (x & 7) || (z & 7) || !blocks) return false;
    Raster *r = surface;
    const LiveMap *map = r->map;
    unsigned ci = (unsigned)z / 32 * 64 + (unsigned)x / 32;
    unsigned mask = 1u << (((unsigned)z & 31) / 8 * 4 + ((unsigned)x & 31) / 8);
    if (!(map->chunks[ci].visible & mask)) return true;

    int x0 = max_i(x - 1, map->min_x), z0 = max_i(z - 1, map->min_z);
    int x1 = min_i(x + 9, map->max_x), z1 = min_i(z + 9, map->max_z);
    int s = (int)r->scale;
    for (size_t i = 0; i < map->object_count; ++i) {
        ObjectDraw *o = &r->objects[i];
        if (!o->valid || o->part.connects || o->part.sprite >= r->atlas->sprite_count ||
            !overlap(o->x, o->z, o->w, o->d, x, z, x+8, z+8)) continue;
        int left = o->left - r->pixel_x, top = o->top - r->pixel_z;
        x0 = max_i(map->min_x, min_i(x0, map->min_x + max_i(0,left) / s));
        z0 = max_i(map->min_z, min_i(z0, map->min_z + max_i(0,top) / s));
        x1 = min_i(map->max_x, max_i(x1, map->min_x + (left+o->size+s-1) / s));
        z1 = min_i(map->max_z, max_i(z1, map->min_z + (top+o->size+s-1) / s));
    }
    /* Include every source pixel in each 4x4 filter group. Capture bounds
       start and end on eight-block cells, so these edges align in texture space
       for any integer map scale. The added border is at most three blocks. */
    x0 = map->min_x + ((x0 - map->min_x) & ~3);
    z0 = map->min_z + ((z0 - map->min_z) & ~3);
    x1 = min_i(map->max_x, map->min_x + ((x1 - map->min_x + 3) & ~3));
    z1 = min_i(map->max_z, map->min_z + ((z1 - map->min_z + 3) & ~3));
    unsigned width = (unsigned)(x1-x0)*r->scale, height = (unsigned)(z1-z0)*r->scale;
    uint8_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) return false;

    /* Keep the stored columns current for this cell so links toward blocks follow edits. */
    if (map->chunks[ci].columns) live_columns_read(r->atlas, blocks, map->ceiling, mask, map->chunks[ci].columns);
    scan_chunk(r, ci, mask);
    for (int j = z; j < z+8; ++j)
        for (int i = x; i < x+8; ++i) {
            Link *cell = link_at(r, i, j);
            if (cell) *cell = (Link){0};
        }
    for (size_t i = 0; i < map->object_count; ++i) {
        ObjectDraw *draw = &r->objects[i];
        if (!draw->valid || !overlap(draw->x, draw->z, draw->w, draw->d, x, z, x+8, z+8)) continue;
        const LiveObject *o = &map->objects[i];
        draw->shown = visible_object(r, o, draw);
        mark_links(r, o, draw);
    }
    r->target = (LiveRectangle){pixels, (unsigned)px(r,x0), (unsigned)pz(r,z0), width, height};
    fill_background(r);
    paint_region(r, x0, z0, x1, z1);
    draw_objects(r);
    *rectangle = r->target;
    r->target = (LiveRectangle){0};
    return true;
}

static bool cell_exposed(const LiveMap *map, unsigned cell) {
    unsigned x = cell % 256, z = cell / 256;
    return (map->chunks[z/4*64+x/4].visible & (1u << (z%4*4+x%4))) != 0;
}

static void mark_object_pixels(const Raster *r, const LiveObject *o, const ObjectDraw *draw,
                               uint64_t dirty[LIVE_CELL_WORDS]) {
    bool linked = draw->part.connects || link_partner(o->variation);
    if (!draw->shown || (!linked && draw->part.sprite >= r->atlas->sprite_count)) return;
    int x0, z0, x1, z1;
    if (linked) {
        /* Neighbouring pieces can gain or lose a rail when this object changes. */
        x0 = draw->x - 1; z0 = draw->z - 1;
        x1 = draw->x + draw->w + 1; z1 = draw->z + draw->d + 1;
        if (!draw->part.connects && draw->part.sprite < r->atlas->sprite_count) {
            int left = draw->left - r->pixel_x, top = draw->top - r->pixel_z, s = (int)r->scale;
            x0 = min_i(x0, r->map->min_x + max_i(0,left) / s);
            z0 = min_i(z0, r->map->min_z + max_i(0,top) / s);
            x1 = max_i(x1, r->map->min_x + (left+draw->size+s-1) / s);
            z1 = max_i(z1, r->map->min_z + (top+draw->size+s-1) / s);
        }
    } else {
        int left = draw->left - r->pixel_x, top = draw->top - r->pixel_z, s = (int)r->scale;
        x0 = r->map->min_x + max_i(0,left) / s;
        z0 = r->map->min_z + max_i(0,top) / s;
        x1 = r->map->min_x + (left+draw->size+s-1) / s;
        z1 = r->map->min_z + (top+draw->size+s-1) / s;
    }
    x0 = max_i(r->map->min_x, x0); z0 = max_i(r->map->min_z, z0);
    x1 = min_i(r->map->max_x, x1); z1 = min_i(r->map->max_z, z1);
    if (x1 <= x0 || z1 <= z0) return;
    for (int z = z0/8; z <= (z1-1)/8; ++z)
        for (int x = x0/8; x <= (x1-1)/8; ++x) {
            unsigned cell = (unsigned)(z*256+x);
            if (cell_exposed(r->map, cell)) dirty[cell/64] |= UINT64_C(1) << (cell%64);
        }
}

int live_object_order(const void *left, const void *right) {
    const LiveObject *a = left, *b = right;
    return (a->record > b->record) - (a->record < b->record);
}

static bool same_object(const LiveObject *a, const LiveObject *b) {
    return a->record == b->record && a->x == b->x && a->z == b->z &&
           a->y == b->y && a->variation == b->variation && a->rotation == b->rotation;
}

static void widen_links(const LiveObject *o, const ObjectDraw *draw, int area[4]) {
    if (!marks_links(o, draw)) return;
    area[0] = min_i(area[0], draw->x); area[1] = min_i(area[1], draw->z);
    area[2] = max_i(area[2], draw->x + draw->w); area[3] = max_i(area[3], draw->z + draw->d);
}

bool live_surface_replace_objects(LiveSurface *surface, LiveObject *objects, size_t count,
                                  uint64_t dirty[LIVE_CELL_WORDS], unsigned *changes) {
    Raster *r = surface;
    LiveMap *map = r->map;
    *changes = 0;
    if (count == map->object_count) {
        size_t i = 0;
        while (i < count && same_object(&objects[i], &map->objects[i])) ++i;
        if (i == count) return true;
    }

    ObjectDraw *draws = malloc((count ? count : 1) * sizeof *draws); /* every entry is assigned */
    if (!draws) return false;
    /* Links only change where a linking piece was added or removed. */
    int area[4] = {INT_MAX, INT_MAX, INT_MIN, INT_MIN};
    size_t i = 0, j = 0;
    while (i < map->object_count || j < count) {
        const LiveObject *old = i < map->object_count ? &map->objects[i] : NULL;
        const LiveObject *now = j < count ? &objects[j] : NULL;
        if (old && now && same_object(old, now)) {
            draws[j++] = r->objects[i++];
            continue;
        }

        bool remove = old && (!now || old->record <= now->record);
        bool add = now && (!old || now->record <= old->record);
        if (remove) {
            mark_object_pixels(r, old, &r->objects[i], dirty);
            widen_links(old, &r->objects[i], area);
            ++i;
        }
        if (add) {
            draws[j] = describe_object(r, now);
            mark_object_pixels(r, now, &draws[j], dirty);
            widen_links(now, &draws[j], area);
            ++j;
        }
        ++*changes;
    }
    const int lx0 = area[0], lz0 = area[1], lx1 = area[2], lz1 = area[3];
    if (lx0 < lx1 && lz0 < lz1) {
        for (int z = lz0; z < lz1; ++z)
            for (int x = lx0; x < lx1; ++x) {
                Link *cell = link_at(r, x, z);
                if (cell) *cell = (Link){0};
            }
        for (size_t k = 0; k < count; ++k)
            if (overlap(draws[k].x, draws[k].z, draws[k].w, draws[k].d, lx0, lz0, lx1, lz1))
                mark_links_in(r, &objects[k], &draws[k], lx0, lz0, lx1, lz1);
    }
    free(r->objects);
    r->objects = draws;
    free(map->objects);
    map->objects = objects;
    map->object_count = map->object_capacity = count;
    return true;
}

bool live_surface_redraw_cell(LiveSurface *surface, unsigned cell, LiveRectangle *rectangle) {
    *rectangle = (LiveRectangle){0};
    if (cell >= LIVE_CELL_COUNT || !cell_exposed(surface->map, cell)) return true;
    return live_surface_redraw_cells(surface, cell%256, cell/256, cell%256, cell/256, rectangle);
}

bool live_surface_redraw_cells(LiveSurface *surface, unsigned cx0, unsigned cz0, unsigned cx1, unsigned cz1,
                               LiveRectangle *rectangle) {
    *rectangle = (LiveRectangle){0};
    Raster *r = surface;
    if (cx1 >= 256 || cz1 >= 256 || cx0 > cx1 || cz0 > cz1) return true;
    int x0 = max_i(r->map->min_x,(int)cx0*8), z0 = max_i(r->map->min_z,(int)cz0*8);
    int x1 = min_i(r->map->max_x,(int)cx1*8+8), z1 = min_i(r->map->max_z,(int)cz1*8+8);
    if (x1 <= x0 || z1 <= z0) return true;
    unsigned width = (unsigned)(x1-x0)*r->scale, height = (unsigned)(z1-z0)*r->scale;
    uint8_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) return false;
    r->target = (LiveRectangle){pixels, (unsigned)px(r,x0), (unsigned)pz(r,z0), width, height};
    fill_background(r);
    paint_region(r, x0, z0, x1, z1);
    draw_objects(r);
    *rectangle = r->target;
    r->target = (LiveRectangle){0};
    return true;
}
