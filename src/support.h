/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_SUPPORT_H
#define MINIMAP_SUPPORT_H
#include <modtopia/modtopia.h>
#include <stdbool.h>
enum SupportReason {
    SUPPORT_WRITE, SUPPORT_TITLE, SUPPORT_TERRAIN, SUPPORT_POSITION, SUPPORT_SCALE,
    SUPPORT_MARKER, SUPPORT_AVAILABILITY, SUPPORT_COMPOSITION, SUPPORT_ORDER,
    SUPPORT_ZOOM, SUPPORT_CANVAS_LOSS, SUPPORT_CANVAS_OPEN, SUPPORT_CANVAS_WAIT,
    SUPPORT_VIEW_LIMIT, SUPPORT_VIEW_UNKNOWN, SUPPORT_LEVEL_WRITE,
    SUPPORT_ROUTE_UNKNOWN, SUPPORT_SOURCE_UNKNOWN, SUPPORT_REASONS
};
void support_init(const MtHost *,MtMod *);
/* No host calls: safe under a module's metadata lock. Reports cumulative totals.
   A reason is latched once per session, not once per tick or diagnostic eviction. */
void support_observe(unsigned,uint64_t,uint64_t,uint64_t);
bool support_frame(uint64_t);
#endif
