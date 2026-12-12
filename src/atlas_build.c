/* Read-only atlas generation from Pokopia 2.0.1 or 3.0.0 game data. */
#include "atlas_io.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "live_render.h"
#include "atlas_sampling.h"


#include "pkreader.h"
#include "pkicons.h"

/* ITEMS: item ids stay below 6000 (the game's own limit 0x176f in 3.0.0; 2.0.1 used 4600). */
enum { ITEMS = 6000, BLOCKS = 2048, PARTS = 4096,
       TILE_BYTES = 16*16*4, SPRITE_BYTES = 24*24*4, MAX_BYTES = 32*1024*1024 };
typedef struct { uint8_t *p; size_t n; } Blob;
typedef struct { FILE *file; uint64_t offset, size; } Span;
typedef struct { AtlasPath root[ATLAS_PATH]; Blob image_index; uint64_t entries, image_data_end; FILE *image; } Rom;
/* Game data access goes through the MIT pkreader/pkicons library (clean-room, see
   research/clean-room-readers); this file only adapts the host's folder / RomFS image access. */
typedef struct { Rom rom; pk_io io; pk_archive *archive; pk_assets *assets; pk_icons *icons; } Source;
typedef struct { uint8_t pixels[SPRITE_BYTES], tile[TILE_BYTES]; bool found, top; } Art;

static uint16_t u16(const uint8_t *p) { return p[0] | p[1]<<8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p+2)<<16; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p+4)<<32; }
static void put16(uint8_t *p, unsigned n) { p[0] = n; p[1] = n>>8; }
static void put32(uint8_t *p, unsigned n) { put16(p,n); put16(p+2,n>>16); }
static bool fits(uint64_t at, uint64_t len, uint64_t size) { return at <= size && len <= size-at; }

static bool read_bytes(Span f, uint64_t at, void *p, size_t n) {
    return f.file && fits(at,n,f.size) && at <= INT64_MAX && f.offset <= INT64_MAX-at &&
           !atlas_seek(f.file,(int64_t)(f.offset+at),SEEK_SET) && fread(p,1,n,f.file)==n;
}
static Blob load_bytes(Span f, uint64_t at, uint64_t n) {
    if (!n || n > MAX_BYTES || !fits(at,n,f.size)) return (Blob){0};
    uint8_t *p = malloc((size_t)n);
    if (!p || !read_bytes(f,at,p,(size_t)n)) { free(p); return (Blob){0}; }
    return (Blob){p,(size_t)n};
}
static Span open_file(const AtlasPath *path) {
    FILE *f = atlas_open_read(path);
    if (!f) return (Span){0};
    int64_t n = atlas_seek(f,0,SEEK_END) ? -1 : atlas_tell(f);
    if (n < 0) { fclose(f); return (Span){0}; }
    return (Span){f,0,(uint64_t)n};
}
static void close_span(const Rom *r, Span f) { if (f.file && f.file != r->image) fclose(f.file); }

/* Host file access: a RomFS folder or a DMROMFS1 image produced by the runtime. */
static Span rom_file(const Rom *r, const char *path) {
    if (!r->image) {
        AtlasPath full[ATLAS_PATH];
        if (!atlas_path_join(full,r->root,path)) return (Span){0};
        return open_file(full);
    }
    const uint8_t *i = r->image_index.p;
    uint64_t names = r->entries*24, current = 0;
    while (*path) {
        const char *slash = strchr(path,'/');
        size_t len = slash ? (size_t)(slash-path) : strlen(path);
        const uint8_t *dir = i+current*24;
        uint64_t start = u64(dir), count = u64(dir+8);
        bool matched = false;
        if (dir[22] || !fits(start,count,r->entries) || start <= current) return (Span){0};
        for (uint64_t j=start; j<start+count; ++j) {
            const uint8_t *entry = i+j*24;
            uint64_t name = names+u32(entry+16);
            if (u16(entry+20)==len && fits(name,len,r->image_index.n) && !memcmp(i+name,path,len)) {
                if (!slash) {
                    uint64_t off=u64(entry), size=u64(entry+8);
                    return entry[22]==1 && fits(off,size,r->image_data_end) ? (Span){r->image,off,size} : (Span){0};
                }
                current=j; matched=true; break;
            }
        }
        if (!matched) break;
        path=slash+1;
    }
    return (Span){0};
}

static bool open_rom(Rom *r, const AtlasPath *path) {
    if (!path || !*path) return false;
    size_t length = 0;
    while (length < ATLAS_PATH && path[length]) ++length;
    if (length == ATLAS_PATH) return false;
    memcpy(r->root, path, (length + 1) * sizeof *path);
    if (atlas_path_is_directory(path)) return true;
    Span f=open_file(path);
    uint8_t head[32];
    if (read_bytes(f,0,head,sizeof head) && !memcmp(head,"DMROMFS1",8)) {
        uint64_t start=u64(head+8), size=u64(head+16), count=u64(head+24);
        if (count && count<=size/24 && start>=32 && fits(start,size,f.size)) {
            r->image_index=load_bytes(f,start,size);
            if (r->image_index.p) {
                r->image=f.file; r->entries=count; r->image_data_end=start; return true;
            }
        }
    }
    close_span(r,f);
    return false;
}

/* pk_io adapter over rom_file / read_bytes. */
static void *io_open(void *ctx, const char *relpath, uint64_t *size) {
    Span f=rom_file(ctx,relpath);
    if (!f.file) return NULL;
    Span *h=malloc(sizeof *h);
    if (!h) { close_span(ctx,f); return NULL; }
    *h=f; *size=f.size; return h;
}
static int io_read(void *ctx, void *file, uint64_t offset, void *buf, size_t n) {
    (void)ctx; return read_bytes(*(Span *)file,offset,buf,n) ? 0 : -1;
}
static void io_close(void *ctx, void *file) { close_span(ctx,*(Span *)file); free(file); }

static Blob entry(const Source *s, unsigned id) {
    pk_idx_entry e;
    if (pk_archive_entry(s->archive,id,&e)!=PK_OK || !e.stored_size || e.raw_size>MAX_BYTES) return (Blob){0};
    uint8_t *p=malloc(e.raw_size?(size_t)e.raw_size:1);
    size_t n=0;
    if (!p || pk_archive_read(s->archive,id,p,(size_t)e.raw_size,&n)!=PK_OK || !n) { free(p); return (Blob){0}; }
    return (Blob){p,n};
}
static Blob asset_blob(const Source *s, uint32_t id, uint32_t type) {
    size_t index; pk_asset_record r;
    if (pk_icons_asset_index(s->icons,id,&index)!=PK_OK || pk_assets_record(s->assets,index,&r)!=PK_OK ||
        r.type_hash!=type || !r.raw_size || r.raw_size>MAX_BYTES) return (Blob){0};
    uint8_t *p=malloc(r.raw_size);
    size_t n=0;
    if (!p || pk_assets_read(s->assets,index,p,r.raw_size,&n)!=PK_OK) { free(p); return (Blob){0}; }
    return (Blob){p,n};
}


/* Part flag: 1 = connecting piece. The model has all six connection meshes
   (u16 +0x4a..+0x54), the set the game's connection routine (main+0x8ed120) uses. */
static unsigned connecting(const uint8_t *model_row) {
    if (!model_row) return 0;
    for (unsigned o=0x4a;o<=0x54;o+=2) if (!u16(model_row+o)) return 0;
    return 1;
}

/* Border tile variations (game item names "... border (line/corner/single)").
   Part byte 7 = 16 + family * 3 + piece; see FENCE-SPEC.txt section 6. */
static unsigned border_code(unsigned variation) {
    static const uint16_t pieces[3][3] = {{732, 734, 733}, {577, 578, 579}, {580, 581, 582}};
    for (unsigned f = 0; f < 3; ++f)
        for (unsigned k = 0; k < 3; ++k)
            if (pieces[f][k] == variation) return 16 + f * 3 + k;
    return 0;
}

enum { SOURCE_SIDE = 96, TERRAIN_SIDE = 16, SPRITE_SIDE = 24 };

static void make_sprite(const uint8_t *raw, uint8_t *sprite) {
    unsigned left = SOURCE_SIDE, top = SOURCE_SIDE, right = 0, bottom = 0;
    for (unsigned y = 0; y < SOURCE_SIDE; ++y)
        for (unsigned x = 0; x < SOURCE_SIDE; ++x)
            if (raw[(y * SOURCE_SIDE + x) * 4 + 3] >= 32) {
                left = sampling_min(left, x); top = sampling_min(top, y);
                right = sampling_max(right, x + 1); bottom = sampling_max(bottom, y + 1);
            }
    if (left >= right || top >= bottom) return;
    unsigned sw = right - left, sh = bottom - top, extent = sampling_max(sw, sh);
    unsigned dw = sampling_max(1, (SPRITE_SIDE * sw + extent / 2) / extent);
    unsigned dh = sampling_max(1, (SPRITE_SIDE * sh + extent / 2) / extent);
    unsigned dx = (SPRITE_SIDE - dw) / 2, dy = (SPRITE_SIDE - dh) / 2;
    const uint8_t *crop = raw + (top * SOURCE_SIDE + left) * 4;
    for (unsigned y = 0; y < dh; ++y)
        for (unsigned x = 0; x < dw; ++x)
            sample_area(crop, SOURCE_SIDE, sw, sh, dw, dh, x, y,
                        sprite + ((dy + y) * SPRITE_SIDE + dx + x) * 4);
}

static const uint8_t *art_pixel(const uint8_t *raw, unsigned x, unsigned y) {
    return raw + (y * SOURCE_SIDE + x) * 4;
}

static void make_tile(const uint8_t *raw, uint8_t *tile) {
    /* Project the upper face to a square. The inset avoids inked contours and side faces. */
    unsigned opaque = 0;
    for (unsigned y = 0; y < TERRAIN_SIDE; ++y)
        for (unsigned x = 0; x < TERRAIN_SIDE; ++x) {
            float u = .14f + .72f * (x + .5f) / TERRAIN_SIDE;
            float v = .14f + .72f * (y + .5f) / TERRAIN_SIDE;
            float sx = (16 + 44*u)*(1-v) + (33 + 48*u)*v;
            float sy = (22 -  9*u)*(1-v) + (41 - 11*u)*v;
            const uint8_t *p = art_pixel(raw, (unsigned)sx, (unsigned)sy);
            memcpy(tile + (y * TERRAIN_SIDE + x) * 4, p, 4);
            opaque += p[3] >= 248;
        }
    if (opaque == TERRAIN_SIDE * TERRAIN_SIDE) return;
    /* Irregular items can leave holes in that projection. Try the central top-face strip. */
    const uint8_t *crop = art_pixel(raw, 34, 22);
    const uint8_t *colour = NULL;
    unsigned distance = SOURCE_SIDE * SOURCE_SIDE;
    for (unsigned y = 22; y < 32; ++y)
        for (unsigned x = 34; x < 62; ++x) {
            int dx = (int)x - 48, dy = (int)y - 27;
            unsigned d = (unsigned)(dx * dx + dy * dy);
            const uint8_t *p = art_pixel(raw, x, y);
            if (p[3] >= 248 && d < distance) { colour = p; distance = d; }
        }
    if (!colour) return;
    for (unsigned y = 0; y < TERRAIN_SIDE; ++y)
        for (unsigned x = 0; x < TERRAIN_SIDE; ++x) {
            uint8_t *p = tile + (y * TERRAIN_SIDE + x) * 4;
            sample_area(crop, SOURCE_SIDE, 28, 10, TERRAIN_SIDE, TERRAIN_SIDE, x, y, p);
            if (p[3] < 248) memcpy(p, colour, 4);
        }
}

/* Top-face corners of the 200 px item icon (left, back, right, front): the mean
   top face of all ground icons. Tile x runs left->back, y runs left->front. */
static const float TOP_FACE[4][2] = {{34.7f, 41.7f}, {121.3f, 28.7f}, {169.1f, 59.9f}, {76.4f, 76.3f}};
enum { FACE_SIDE = 200, TILE_SUPERSAMPLE = 4 };

static void bilinear(const uint8_t *rgba, unsigned width, unsigned x0, unsigned y0, unsigned x1,
                     unsigned y1, float x, float y, float out[4]) {
    x -= .5f; y -= .5f;
    float fx = floorf(x), fy = floorf(y);
    const float wx = x - fx, wy = y - fy;
    for (unsigned j = 0; j < 2; ++j)
        for (unsigned i = 0; i < 2; ++i) {
            int px = (int)fx + (int)i, py = (int)fy + (int)j;
            px = px < (int)x0 ? (int)x0 : px >= (int)x1 ? (int)x1 - 1 : px;
            py = py < (int)y0 ? (int)y0 : py >= (int)y1 ? (int)y1 - 1 : py;
            const uint8_t *p = rgba + ((size_t)py * width + (unsigned)px) * 4;
            const float w = (i ? wx : 1 - wx) * (j ? wy : 1 - wy), a = w * p[3];
            for (unsigned c = 0; c < 3; ++c) out[c] += p[c] * a;
            out[3] += a;
        }
}

static bool make_face_tile(const uint8_t *rgba, unsigned width, unsigned x0, unsigned y0,
                           unsigned x1, unsigned y1, uint8_t *tile) {
    const float scale_x = (float)(x1 - x0) / FACE_SIDE, scale_y = (float)(y1 - y0) / FACE_SIDE;
    const float inset = .04f, n = TILE_SUPERSAMPLE * TILE_SUPERSAMPLE;
    float colour[TERRAIN_SIDE * TERRAIN_SIDE][3], lum[TERRAIN_SIDE * TERRAIN_SIDE];
    for (unsigned y = 0; y < TERRAIN_SIDE; ++y)
        for (unsigned x = 0; x < TERRAIN_SIDE; ++x) {
            float sum[4] = {0};
            for (unsigned j = 0; j < TILE_SUPERSAMPLE; ++j)
                for (unsigned i = 0; i < TILE_SUPERSAMPLE; ++i) {
                    const float u = inset + (1 - 2 * inset) * (x + (i + .5f) / TILE_SUPERSAMPLE) / TERRAIN_SIDE;
                    const float v = inset + (1 - 2 * inset) * (y + (j + .5f) / TILE_SUPERSAMPLE) / TERRAIN_SIDE;
                    float p[2];
                    for (unsigned k = 0; k < 2; ++k)
                        p[k] = (TOP_FACE[0][k] * (1 - u) + TOP_FACE[1][k] * u) * (1 - v) +
                               (TOP_FACE[3][k] * (1 - u) + TOP_FACE[2][k] * u) * v;
                    bilinear(rgba, width, x0, y0, x1, y1, x0 + p[0] * scale_x, y0 + p[1] * scale_y, sum);
                }
            if (sum[3] < n * 248.f) return false; /* Holes: irregular icon, use the old path. */
            const unsigned k = y * TERRAIN_SIDE + x;
            for (unsigned c = 0; c < 3; ++c) colour[k][c] = sum[c] / sum[3];
            lum[k] = (colour[k][0] + colour[k][1] + colour[k][2]) / 3;
        }
    /* Even out the icon's lighting: fit a plane to the brightness and divide it out. */
    float mean = 0, gx = 0, gy = 0, norm = 0;
    for (unsigned k = 0; k < TERRAIN_SIDE * TERRAIN_SIDE; ++k) {
        const float a = ((float)(k % TERRAIN_SIDE) - 7.5f) / TERRAIN_SIDE;
        const float b = ((float)(k / TERRAIN_SIDE) - 7.5f) / TERRAIN_SIDE;
        mean += lum[k]; gx += lum[k] * a; gy += lum[k] * b; norm += a * a;
    }
    mean /= TERRAIN_SIDE * TERRAIN_SIDE; gx /= norm; gy /= norm;
    for (unsigned k = 0; k < TERRAIN_SIDE * TERRAIN_SIDE; ++k) {
        const float a = ((float)(k % TERRAIN_SIDE) - 7.5f) / TERRAIN_SIDE;
        const float b = ((float)(k / TERRAIN_SIDE) - 7.5f) / TERRAIN_SIDE;
        const float plane = mean + gx * a + gy * b;
        float f = plane > 1 ? mean / plane : 1;
        f = f < .7f ? .7f : f > 1.4f ? 1.4f : f;
        for (unsigned c = 0; c < 3; ++c) {
            const float value = colour[k][c] * f + .5f;
            tile[k * 4 + c] = (uint8_t)(value > 255 ? 255 : value);
        }
        tile[k * 4 + 3] = 255;
    }
    return true;
}

/* Building pieces drawn as a top view instead of an icon. Each icon's upper surface was
   measured by hand on the 200 px icon (back-left, back-right, front-right, front-left);
   the texture's top edge is the piece's back (ridge, top step). `zoom` widens the sampled
   area about its centre so small pieces keep transparent space around them. Hipped and
   valley pieces are put together from the sloped roof of the same material. */
enum { SHAPE_FLAT, SHAPE_SLOPE, SHAPE_HIP, SHAPE_VALLEY, SHAPE_STEPS, SHAPE_WOOD_STEPS,
       SHAPE_PLANKS, SHAPE_PATH, SHAPE_STONES, SHAPE_SAME_AS, SHAPES };
static const struct { float quad[4][2], zoom; } SHAPE[SHAPES] = {
    {{{60, 53}, {190, 70}, {152, 125}, {10, 100}}, 1.f},
    {{{63, 23}, {162, 30}, {133, 167}, {28, 152}}, 1.f},
    {{{0}}, 0}, {{{0}}, 0},
    {{{52, 28}, {167, 33}, {140, 150}, {22, 132}}, 1.15f},
    {{{50, 30}, {163, 37}, {140, 147}, {20, 137}}, 1.15f},
    {{{58, 42}, {195, 64}, {164, 148}, {8, 114}}, 1.15f},
    {{{55, 50}, {193, 72}, {157, 147}, {8, 113}}, 1.5f},
    {{{70, 50}, {195, 55}, {165, 150}, {5, 125}}, 1.6f},
    {{{0}}, 0}, /* copies the top view of another item */
};
/* item, shape, source item: the sloped roof of the same material for hipped and valley
   pieces, or the item whose top view is reused (SHAPE_SAME_AS). */
static const uint16_t BUILDING[][3] = {
    {1407, SHAPE_FLAT}, {453, SHAPE_FLAT}, {1975, SHAPE_FLAT}, {1980, SHAPE_FLAT}, {1969, SHAPE_FLAT}, {563, SHAPE_FLAT},
    {1409, SHAPE_SLOPE}, {454, SHAPE_SLOPE}, {1977, SHAPE_SLOPE}, {1981, SHAPE_SLOPE}, {1971, SHAPE_SLOPE}, {564, SHAPE_SLOPE},
    {1420, SHAPE_HIP, 1409}, {455, SHAPE_HIP, 454}, {1978, SHAPE_HIP, 1977}, {1982, SHAPE_HIP, 1981},
    {1972, SHAPE_HIP, 1971}, {566, SHAPE_HIP, 564},
    {1421, SHAPE_VALLEY, 1409}, {456, SHAPE_VALLEY, 454}, {1979, SHAPE_VALLEY, 1977}, {1983, SHAPE_VALLEY, 1981},
    {1973, SHAPE_VALLEY, 1971}, {567, SHAPE_VALLEY, 564},
    {1476, SHAPE_STEPS}, {1809, SHAPE_STEPS}, {1518, SHAPE_STEPS}, {530, SHAPE_STEPS}, {1398, SHAPE_STEPS},
    {1810, SHAPE_STEPS}, {1866, SHAPE_STEPS}, {1405, SHAPE_WOOD_STEPS},
    {1414, SHAPE_PLANKS}, {695, SHAPE_PATH}, {1519, SHAPE_STONES},
    {1375, SHAPE_SAME_AS, 1414}, /* walkway: looks like bridge planks from above */
};
enum { BUILDING_COUNT = sizeof BUILDING / sizeof BUILDING[0] };

static int building(unsigned item) {
    for (unsigned i = 0; i < BUILDING_COUNT; ++i) if (BUILDING[i][0] == item) return (int)i;
    return -1;
}

/* Like bilinear(), but pixels outside the icon's rectangle are transparent. */
static void bilinear_clear(const uint8_t *rgba, unsigned width, unsigned x0, unsigned y0, unsigned x1,
                           unsigned y1, float x, float y, float out[4]) {
    x -= .5f; y -= .5f;
    float fx = floorf(x), fy = floorf(y);
    const float wx = x - fx, wy = y - fy;
    for (unsigned j = 0; j < 2; ++j)
        for (unsigned i = 0; i < 2; ++i) {
            int px = (int)fx + (int)i, py = (int)fy + (int)j;
            if (px < (int)x0 || py < (int)y0 || px >= (int)x1 || py >= (int)y1) continue;
            const uint8_t *p = rgba + ((size_t)py * width + (unsigned)px) * 4;
            const float a = (i ? wx : 1 - wx) * (j ? wy : 1 - wy) * p[3];
            for (unsigned c = 0; c < 3; ++c) out[c] += p[c] * a;
            out[3] += a;
        }
}

static bool make_top_sprite(const uint8_t *rgba, unsigned width, unsigned x0, unsigned y0,
                            unsigned x1, unsigned y1, unsigned shape, uint8_t *sprite) {
    const float scale_x = (float)(x1 - x0) / FACE_SIDE, scale_y = (float)(y1 - y0) / FACE_SIDE;
    const float inset = .03f, n = TILE_SUPERSAMPLE * TILE_SUPERSAMPLE, z = SHAPE[shape].zoom;
    float q[4][2], centre[2] = {0};
    for (unsigned k = 0; k < 2; ++k) {
        for (unsigned c = 0; c < 4; ++c) centre[k] += SHAPE[shape].quad[c][k] / 4;
        for (unsigned c = 0; c < 4; ++c) q[c][k] = centre[k] + (SHAPE[shape].quad[c][k] - centre[k]) * z;
    }
    unsigned covered = 0;
    for (unsigned y = 0; y < SPRITE_SIDE; ++y)
        for (unsigned x = 0; x < SPRITE_SIDE; ++x) {
            float sum[4] = {0};
            for (unsigned j = 0; j < TILE_SUPERSAMPLE; ++j)
                for (unsigned i = 0; i < TILE_SUPERSAMPLE; ++i) {
                    const float u = inset + (1 - 2 * inset) * (x + (i + .5f) / TILE_SUPERSAMPLE) / SPRITE_SIDE;
                    const float v = inset + (1 - 2 * inset) * (y + (j + .5f) / TILE_SUPERSAMPLE) / SPRITE_SIDE;
                    float p[2];
                    for (unsigned k = 0; k < 2; ++k)
                        p[k] = (q[0][k] * (1 - u) + q[1][k] * u) * (1 - v) + (q[3][k] * (1 - u) + q[2][k] * u) * v;
                    bilinear_clear(rgba, width, x0, y0, x1, y1, x0 + p[0] * scale_x, y0 + p[1] * scale_y, sum);
                }
            uint8_t *out = sprite + (y * SPRITE_SIDE + x) * 4;
            for (unsigned c = 0; c < 3; ++c) out[c] = sum[3] > 0 ? (uint8_t)(sum[c] / sum[3] + .5f) : 0;
            out[3] = (uint8_t)(sum[3] / n + .5f);
            covered += out[3] >= 128;
        }
    return covered >= SPRITE_SIDE * SPRITE_SIDE / 8;
}

/* Hipped or valley corner from a sloped-roof top view: two quarter turns of the slope
   meet on the diagonal from the bottom-left to the top-right corner. */
static void make_corner(const uint8_t *slope, bool hip, uint8_t *sprite) {
    const unsigned n = SPRITE_SIDE;
    for (unsigned y = 0; y < n; ++y)
        for (unsigned x = 0; x < n; ++x) {
            const bool upper = y + x < n - 1;
            /* Hip: upper half turned a quarter clockwise; valley: lower half. */
            const bool turned = hip ? upper : !upper;
            const unsigned sx = turned ? y : x, sy = turned ? n - 1 - x : y;
            uint8_t *out = sprite + (y * n + x) * 4;
            memcpy(out, slope + (sy * n + sx) * 4, 4);
            if (y + x == n - 1)
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned v = hip ? out[c] * 13 / 10 : out[c] * 6 / 10;
                    out[c] = (uint8_t)(v > 255 ? 255 : v);
                }
        }
}

/* Quarter turns of the hipped / valley corner after it is built (in-game test variants). */
#ifndef CORNER_TURN
#define CORNER_TURN 3 /* anticlockwise, confirmed in game */
#endif

static void turn_sprite(uint8_t *sprite, unsigned quarters) {
    uint8_t from[SPRITE_BYTES];
    for (unsigned q = 0; q < (quarters & 3); ++q) {
        memcpy(from, sprite, SPRITE_BYTES);
        for (unsigned y = 0; y < SPRITE_SIDE; ++y)
            for (unsigned x = 0; x < SPRITE_SIDE; ++x) /* clockwise */
                memcpy(sprite + (y * SPRITE_SIDE + x) * 4, from + ((SPRITE_SIDE - 1 - x) * SPRITE_SIDE + y) * 4, 4);
    }
}

static bool make_art(const Source *s,unsigned item,Art *art) {
    /* Item icon: name -> key -> catalog/binding -> sprite table + GT1G page (pkicons). */
    char name[32];
    snprintf(name,sizeof name,"item_%04u_m",item);
    pk_icon_ref ref;
    if (pk_icons_lookup(s->icons,pk_icon_key(name),&ref)!=PK_OK || !ref.texture_id || !ref.sprite_table_id) return false;
    Blob table=asset_blob(s,ref.sprite_table_id,PK_SPRITE_TYPE_HASH);
    pk_sprite sprite;
    bool found=table.p && pk_sprite_table_find(table.p,table.n,name,&sprite)==PK_OK;
    free(table.p);
    if (!found) return false;
    Blob tex=asset_blob(s,ref.texture_id,PK_GT1G_TYPE_HASH);
    if (!tex.p) return false;
    pk_gt1g_info info;
    uint8_t *rgba=NULL; size_t rgba_n=0;
    bool okay=false;
    if (pk_gt1g_decode_texture(tex.p,tex.n,sprite.page,&info,&rgba,&rgba_n)!=PK_OK) goto texture_done;
    unsigned width=info.width, height=info.height;
    if (width<4 || height<4 || width>4096 || height>4096 || rgba_n!=(size_t)width*height*4) goto texture_done;
    unsigned x0=lroundf(sprite.u0*width), y0=lroundf(sprite.v0*height);
    unsigned x1=lroundf(sprite.u1*width), y1=lroundf(sprite.v1*height);
    if (x1<=x0 || y1<=y0 || x1>width || y1>height) goto texture_done;
    uint8_t raw[SOURCE_SIDE * SOURCE_SIDE * 4];
    for (unsigned y = 0; y < SOURCE_SIDE; ++y)
        for (unsigned x = 0; x < SOURCE_SIDE; ++x) {
            unsigned ix = x0 + (2*x + 1)*(x1 - x0)/(2*SOURCE_SIDE);
            unsigned iy = y0 + (2*y + 1)*(y1 - y0)/(2*SOURCE_SIDE);
            memcpy(raw + (y*SOURCE_SIDE+x)*4, rgba + ((size_t)iy*width+ix)*4, 4);
        }
    if (!make_face_tile(rgba, width, x0, y0, x1, y1, art->tile)) make_tile(raw, art->tile);
    make_sprite(raw, art->pixels);
    const int b = building(item);
    if (b >= 0 && SHAPE[BUILDING[b][1]].zoom > 0) {
        uint8_t top[SPRITE_BYTES];
        if (make_top_sprite(rgba, width, x0, y0, x1, y1, BUILDING[b][1], top)) {
            memcpy(art->pixels, top, SPRITE_BYTES);
            art->top = true;
        }
    }
    okay=true;
texture_done:
    free(rgba); free(tex.p);
    if (okay) art->found=true;
    return okay;
}

/* Ground the game has no artwork for: one soil colour with a faint 4x4 checker, so it
   reads as ground without standing out. The same for every such block. */
static void fallback_tile(uint8_t *p) {
    static const uint8_t SOIL[3] = {124, 108, 84};
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x) {
            uint8_t *px = p + (y * 16 + x) * 4;
            const int lift = ((x / 4 + y / 4) & 1) ? 5 : -5;
            for (unsigned c = 0; c < 3; ++c) px[c] = (uint8_t)(SOIL[c] + lift);
            px[3] = 255;
        }
}
/* The game data the atlas reads (mit-native-rules REPORT.txt sections 1-3): each table
   is a 64-byte header whose first word is the row count, then fixed-size rows. A table is
   usable when it holds every row this file indexes; anything shorter stops the build. */
/* The archive's entry count tells the game version apart (2.0.1: the bound of the game's own
   lookup, main+0x1121c70). 3.0.0 moved every table four entries on and inserted bytes into the
   part row: category +0x35 -> +0x3a, liquid +0x37 -> +0x3c (the same five liquid parts). */
typedef struct {
    unsigned archive_entries, blocks, parts, variations, sizes, models;
    unsigned part_stride, part_category, part_liquid;
} GameData;
static const GameData GAME_DATA[] = {
    {12298, 34, 40, 41, 42, 44, 80, 0x35, 0x37}, /* 2.0.1 */
    {12897, 38, 44, 45, 46, 48, 84, 0x3a, 0x3c}, /* 3.0.0 */
};
enum {
    TABLE_HEADER = 64,
    SIZE_ROWS = 255                /* model +0x5b picks a size row; 255 means none */
};
typedef struct { unsigned entry, rows, stride; Blob *out; } GameTable;

static bool load_tables(const Source *s, const GameTable *tables, unsigned count) {
    bool usable = true;
    for (unsigned i = 0; i < count; ++i) {
        const GameTable *t = &tables[i];
        *t->out = entry(s, t->entry);
        const size_t need = TABLE_HEADER + (size_t)t->rows * t->stride;
        if (!t->out->p || t->out->n < need || u32(t->out->p) < t->rows) usable = false;
    }
    return usable;
}
uint8_t *generate_game_atlas(const AtlasPath *override_path,size_t *size,unsigned *tiles,unsigned *sprites) {
    Source s={0};
    Blob block={0},part={0},var={0},model={0},dims={0};
    Art *art=NULL;
    uint8_t *result=NULL;
    AtlasPath path[ATLAS_PATH];
    *size=0; *tiles=0; *sprites=0;
    if (!(override_path ? open_rom(&s.rom,override_path) : atlas_rom_path(path) && open_rom(&s.rom,path))) goto done;
    s.io=(pk_io){&s.rom,io_open,io_read,io_close};
    if (pk_archive_open_io(&s.archive,&s.io,"LI_C0_R.IDX","LD_C0_R.BIN")!=PK_OK) goto done;
    const GameData *data = NULL;
    for (unsigned i = 0; i < sizeof GAME_DATA / sizeof *GAME_DATA; ++i)
        if (pk_archive_count(s.archive) == GAME_DATA[i].archive_entries) data = &GAME_DATA[i];
    if (!data) goto done;
    const unsigned stride = data->part_stride, category_at = data->part_category, liquid_at = data->part_liquid;
    const GameTable tables[] = {
        {data->blocks, BLOCKS, 16, &block},       /* voxel id -> +8 part */
        {data->parts, PARTS, stride, &part},      /* part -> +6 item, category, liquid */
        {data->variations, PARTS, 16, &var},      /* variation -> +0 model, +4 part */
        {data->sizes, SIZE_ROWS, 4, &dims},       /* size row -> width, height, depth */
        {data->models, PARTS, 100, &model},       /* model -> +0x4a.. connecting meshes, +0x5b size row */
    };
    if (!load_tables(&s, tables, sizeof tables / sizeof tables[0])) goto done;
    if (pk_assets_open_io(&s.assets,&s.io,"motor_asset_re/KIDS_PLATFORM_OUNCE")!=PK_OK ||
        pk_icons_build(&s.icons,s.assets,NULL)!=PK_OK) goto done;
    /* Terrain from the game's own tables (main+0x202518, 0x1046658):
       voxel id -> blocks row +8 part (valid 1..0xfff) -> part row.
       The part's category byte (signed) is the map category: <= 0 is see-through.
       Liquid byte == 8 marks the five liquid parts; their category (1..5) picks the liquid.
       Otherwise the voxel is ground and its tile comes from the part's item (+6).
       Ids 0x486..0x7ff are object references and never ground (kind 0). */
    unsigned lookup[BLOCKS]={0};
    uint8_t kinds[BLOCKS]={0};
    bool needed[ITEMS]={0};
    for (unsigned i=1;i<ATLAS_OBJECT_REFERENCE;++i) {
        unsigned p=u16(block.p+64+i*16+8);
        if (!p || p>=PARTS) continue;
        const uint8_t *row=part.p+64+p*stride;
        int category=(int8_t)row[category_at];
        if (category<=0) continue;
        if (row[liquid_at]==8) {
            if (category>5) continue;
            kinds[i]=(uint8_t)(ATLAS_KIND_LIQUID+category);
        } else {
            kinds[i]=ATLAS_KIND_GROUND;
            unsigned item=u16(row+6);
            if (item<ITEMS) { lookup[i]=item; if (item) needed[item]=true; }
        }
    }
    for (unsigned i=1;i<PARTS;++i) {
        unsigned id=u16(var.p+64+i*16+4);
        if (id>=PARTS) goto done;
        unsigned item=u16(part.p+64+id*stride+6);
        if (item>=ITEMS) goto done;
        if (id && item) needed[item]=true;
    }
    art=calloc(ITEMS,sizeof *art);
    if (!art) goto done;
    uint16_t sprite_ids[ITEMS];
    for (unsigned i=0;i<ITEMS;++i) {
        sprite_ids[i]=UINT16_MAX;
        if (needed[i] && make_art(&s,i,&art[i])) sprite_ids[i]=(uint16_t)(*sprites)++;
    }
    if (*sprites<700 || !art[1002].found || !art[1201].found) goto done;
    for (unsigned i = 0; i < BUILDING_COUNT; ++i) {
        const unsigned item = BUILDING[i][0], source = BUILDING[i][2];
        if (!source || !art[item].found || !art[source].top) continue;
        if (BUILDING[i][1] == SHAPE_SAME_AS) {
            memcpy(art[item].pixels, art[source].pixels, SPRITE_BYTES);
            art[item].top = true;
            continue;
        }
        make_corner(art[source].pixels, BUILDING[i][1] == SHAPE_HIP, art[item].pixels);
        turn_sprite(art[item].pixels, CORNER_TURN);
        art[item].top = true;
    }
    /* In game, flat and sloped roofs face the other way from the icon's back edge. */
    for (unsigned i = 0; i < BUILDING_COUNT; ++i) {
        const unsigned item = BUILDING[i][0], shape = BUILDING[i][1];
        if ((shape == SHAPE_FLAT || shape == SHAPE_SLOPE) && art[item].top) turn_sprite(art[item].pixels, 2);
    }
    size_t base=8+BLOCKS+BLOCKS*TILE_BYTES+PARTS*8;
    size_t length=base+(size_t)*sprites*SPRITE_BYTES;
    result=calloc(1,length);
    if (!result) goto done;
    memcpy(result,"LMA1",4); put32(result+4,*sprites);
    memcpy(result+8,kinds,BLOCKS);
    for (unsigned i=0;i<BLOCKS;++i) {
        uint8_t *tile=result+8+BLOCKS+i*TILE_BYTES;
        fallback_tile(tile);
        if (kinds[i]==ATLAS_KIND_GROUND && lookup[i] && art[lookup[i]].found) {
            ++*tiles;
            const uint8_t *from=art[lookup[i]].tile;
            for (unsigned k=0;k<TILE_BYTES;k+=4)
                for (unsigned c=0;c<3;++c) tile[k+c]=(from[k+c]*from[k+3]+tile[k+c]*(255-from[k+3])+127)/255;
        }
    }
    for (unsigned i=0;i<PARTS;++i) {
        const uint8_t *v=var.p+64+i*16;
        unsigned id=u16(v+4), mid=u16(v), item=id?u16(part.p+64+id*stride+6):0;
        uint8_t *out=result+base-PARTS*8+i*8;
        /* Pokemon Centers (items 2600-2603) already have their own live-map marker. */
        const bool marked=item>=2600 && item<=2603;
        put16(out,marked ? UINT16_MAX : sprite_ids[item]); put16(out+2,item);
        const uint8_t *model_row=id && mid<PARTS ? model.p+64+mid*100 : NULL;
        if (model_row && model_row[0x5b]<255) {
            const uint8_t *sz=dims.p+64+4*model.p[64+mid*100+0x5b];
            for (unsigned j=0;j<3;++j) out[j+4]=sz[j]?sz[j]:1;
        } else out[4]=out[5]=out[6]=1;
        unsigned code=border_code(i) ? border_code(i) : connecting(model_row);
        if (!code && item<ITEMS && art[item].top && sprite_ids[item]!=UINT16_MAX) code=ATLAS_PART_TOP_VIEW;
        out[7]=(uint8_t)code;
    }
    for (unsigned i=0;i<ITEMS;++i)
        if (sprite_ids[i]!=UINT16_MAX) memcpy(result+base+sprite_ids[i]*SPRITE_BYTES,art[i].pixels,SPRITE_BYTES);
    *size=length;
done:
    pk_icons_free(s.icons); pk_assets_close(s.assets); pk_archive_close(s.archive);
    if (s.rom.image) fclose(s.rom.image);
    free(s.rom.image_index.p);free(block.p);
    free(part.p);free(var.p);free(dims.p);free(model.p);free(art);
    return result;
}