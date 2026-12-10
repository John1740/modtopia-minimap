#pragma once
#include <modtopia/modtopia.h>
#include "live_render.h"
#include "map_projection.h"

enum { SNAPSHOT_WIDTH = LIVE_SIDE, SNAPSHOT_HEIGHT = LIVE_SIDE };
int snapshot_init(const MtHost *host, MtMod *mod, uint64_t main_base);
void snapshot_start(uint64_t original, uint64_t frame);
void snapshot_tick(uint64_t frame);
uint64_t snapshot_texture(void);
uint64_t snapshot_hud_texture(void);
void snapshot_invalidate(void);
unsigned snapshot_generation(void);
bool snapshot_can_render(void);
bool snapshot_render(LiveMap *map);
float snapshot_span(void);
bool snapshot_geometry(MapTextureGeometry *geometry);
bool snapshot_can_patch(void);
bool snapshot_cell_visible(unsigned cell);
bool snapshot_patch(unsigned cell, const uint8_t *blocks, uint64_t frame);
/* Reduce one freshly read chunk with the loaded atlas (false until the atlas is ready). */
bool snapshot_columns_read(const uint8_t *raw, unsigned ceiling, LiveColumns *columns);

bool snapshot_has_surface(void);
bool snapshot_replace_objects(LiveObject **objects, size_t count, unsigned *changes);

bool snapshot_chunk_visible(unsigned chunk);

bool snapshot_replace_chunk(unsigned chunk, const LiveObject *local, size_t count, unsigned *changes);

const char *snapshot_asset_status(void);
