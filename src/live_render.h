/* SPDX-License-Identifier: MIT */
/* Block-by-block map renderer for an in-memory capture of the region. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LIVE_SIDE = 4096, LIVE_CHUNKS = 4096, LIVE_PATCH = 32, LIVE_PLANE = 1024 };
/* Atlas block kinds: 0 see-through, 1 ground, 8 + c liquid of map category c
   (1 water, 2 seawater, 3 muddy water, 4 hot-spring water, 5 lava). Voxel ids from
   0x486 up are object references (main+0x202518) and are never ground. */
enum { ATLAS_KIND_GROUND = 1, ATLAS_KIND_LIQUID = 8, ATLAS_LIQUID_LAVA = 5,
       ATLAS_OBJECT_REFERENCE = 0x486,
       ATLAS_PART_TOP_VIEW = 32 /* part byte 7: sprite is a top view, turned with the piece */ };
/* A chunk reduced to what the map draws: per column the top ground block, the liquid
   above it, and one bit per height for a solid voxel (fence rails connect to those). */
typedef struct {
    uint16_t block[LIVE_PLANE], liquid[LIVE_PLANE];
    uint8_t floor[LIVE_PLANE], top[LIVE_PLANE];
    uint64_t solid[LIVE_PLANE][2];
} LiveColumns;
typedef struct {
    uint16_t visible;
    LiveColumns *columns;
} LiveChunk;
typedef struct {
    uint16_t x, z, variation;
    uint8_t y, rotation;
    uint32_t record;
} LiveObject;
typedef struct {
    unsigned area, layer, ceiling, side, generation;
    int x, z, min_x, min_z, max_x, max_z;
    LiveChunk chunks[LIVE_CHUNKS];
    LiveObject *objects;
    size_t object_count, object_capacity;
} LiveMap;
typedef struct {
    uint8_t *file;
    const uint8_t *kind, *tiles, *parts, *sprites;
    unsigned sprite_count;
} LiveAtlas;
typedef struct {
    uint8_t *rgba;
    unsigned extent, scale, objects_drawn, buried;
} LiveImage;

bool live_atlas_read(LiveAtlas *atlas, uint8_t *data, size_t size);
/* Reduce raw chunk voxels (ceiling planes of 32x32 three-byte entries) for the 8x8 cells
   set in region (bit z/8*4 + x/8). */
void live_columns_read(const LiveAtlas *atlas, const uint8_t *raw, unsigned ceiling, unsigned region,
                       LiveColumns *columns);
void live_map_free(LiveMap *map);
bool live_render(LiveMap *map, const LiveAtlas *atlas, LiveImage *image);

typedef struct LiveSurface LiveSurface;
typedef struct {
    uint8_t *rgba;
    unsigned x, z, width, height;
} LiveRectangle;

LiveSurface *live_surface_build(LiveMap *map, const LiveAtlas *atlas, LiveImage *image);
void live_surface_free(LiveSurface *surface);
bool live_surface_patch(LiveSurface *surface, int x, int z, const uint8_t *chunk,
                        LiveRectangle *rectangle);

enum { LIVE_CELL_COUNT = 65536, LIVE_CELL_WORDS = LIVE_CELL_COUNT / 64 };
bool live_surface_replace_objects(LiveSurface *surface, LiveObject *objects, size_t count,
                                  uint64_t dirty[LIVE_CELL_WORDS], unsigned *changes);
bool live_surface_redraw_cell(LiveSurface *surface, unsigned cell, LiveRectangle *rectangle);
/* Redraw the cells x0..x1, z0..z1 (inclusive, cell units) as one rectangle. */
bool live_surface_redraw_cells(LiveSurface *surface, unsigned x0, unsigned z0, unsigned x1, unsigned z1,
                               LiveRectangle *rectangle);

int live_object_order(const void *left, const void *right);
