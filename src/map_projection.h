/* World coordinates of the captured map texture. */
#pragma once
#include <stdint.h>

typedef struct {
    unsigned min[2], max[2], pixels_per_block;
} MapTextureGeometry;

typedef struct {
    float center[2], span;
} MapTextureView;

static inline uint64_t map_geometry_pack(const MapTextureGeometry *g) {
    return (uint64_t)g->min[0] | (uint64_t)g->min[1] << 12 |
           (uint64_t)g->max[0] << 24 | (uint64_t)g->max[1] << 36 |
           (uint64_t)g->pixels_per_block << 48;
}

static inline MapTextureGeometry map_geometry_unpack(uint64_t packed) {
    return (MapTextureGeometry){
        {(unsigned)(packed & 4095), (unsigned)(packed >> 12 & 4095)},
        {(unsigned)(packed >> 24 & 4095), (unsigned)(packed >> 36 & 4095)},
        (unsigned)(packed >> 48)
    };
}

static inline float map_world_to_uv(const MapTextureGeometry *g, unsigned axis, float world, unsigned texture_side) {
    /* 10457ec uses 100 world units per block and adds 102400 on X and Z. */
    float capture_center = ((float)g->min[axis] + (float)g->max[axis]) * .5f;
    float block = (world + 102400.0f) / 100.0f;
    return .5f + (block - capture_center) * (float)g->pixels_per_block / (float)texture_side;
}

static inline MapTextureView map_player_view(const MapTextureGeometry *geometry, const float world[2],
                                             float distance, unsigned texture_side) {
    return (MapTextureView){
        {map_world_to_uv(geometry, 0, world[0], texture_side),
         map_world_to_uv(geometry, 1, world[1], texture_side)},
        distance * geometry->pixels_per_block / (100.0f * texture_side)
    };
}

static inline float map_uv_to_screen(const MapTextureView *view, unsigned axis, float uv,
                                     float screen_center, float pane_size) {
    return screen_center + (uv - view->center[axis]) * pane_size / view->span;
}

static inline void map_native_marker_projection(const MapTextureGeometry *geometry, const MapTextureView *view,
                                                unsigned axis, unsigned texture_side,
                                                float native_origin, float native_extent, float pane_center,
                                                float pane_size, float *center, float *scale) {
    float uv = map_world_to_uv(geometry, axis, native_origin, texture_side);
    *center = map_uv_to_screen(view, axis, uv, pane_center, pane_size);
    *scale = (native_extent / 512.0f) * geometry->pixels_per_block /
             (100.0f * texture_side) * pane_size / view->span;
}
