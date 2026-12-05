/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_OVERLAY_H
#define MINIMAP_OVERLAY_H
#include <modtopia/modtopia.h>
#include <stdbool.h>
void overlay_init(const MtHost *h, MtMod *mod, uint64_t main_base);
void overlay_frame(uint64_t frame);
void overlay_canvas_phase(void);
void overlay_bind(uint64_t widget, uint64_t layout, uint64_t texture, uint64_t record);
void overlay_draw(uint64_t pane);
void overlay_render(uint64_t object);
void overlay_update(uint64_t widget);
void overlay_title_native(uint64_t widget);
void overlay_composition(uint64_t widget);
void overlay_alpha(uint64_t pane);
void overlay_enqueue(uint64_t owner, uint64_t description, uint64_t destination, uint64_t caller, const float *anchor);
void overlay_consume(uint64_t owner, uint64_t request);
void overlay_attachment(uint64_t subject, uint64_t caller);
void overlay_status(void);
void overlay_pokemon_expand(MtHookCtx *ctx);
void overlay_zoom_uv(uint64_t subject, uint64_t pane, uint64_t vertex, uint64_t values, uint64_t caller, uint64_t stack);
#endif

bool overlay_guard_allowed(uint64_t owner);

bool overlay_pokemon_levels_allowed(uint64_t widget);

void overlay_health(void);
