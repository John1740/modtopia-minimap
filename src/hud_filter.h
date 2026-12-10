/* SPDX-License-Identifier: MIT */
#pragma once

#include <math.h>
#include <stdlib.h>
#include "live_render.h"

enum { HUD_BOX_SIZE = 4 };

typedef struct {
    uint16_t linear[256];
    uint8_t srgb[65536];
} HudFilter;

static inline void hud_filter_init(HudFilter *filter) {
    for (unsigned i = 0; i < 256; ++i) {
        double s = i / 255.0;
        double l = s <= .04045 ? s / 12.92 : pow((s + .055) / 1.055, 2.4);
        filter->linear[i] = (uint16_t)(65535.0 * l + .5);
    }
    unsigned s = 0;
    for (unsigned i = 0; i < 65536; ++i) {
        while (s < 255 && 2 * i >= (unsigned)filter->linear[s] + filter->linear[s + 1]) ++s;
        filter->srgb[i] = (uint8_t)s;
    }
}

/* Box averaging uses texture-aligned groups, in linear light.
   Live map rectangles are opaque, including their unexplored background. */
static inline bool hud_reduce(const HudFilter *filter, const LiveRectangle *source,
                              LiveRectangle *result) {
    const unsigned step = HUD_BOX_SIZE;
    *result = (LiveRectangle){0};
    if (!source->rgba || !source->width || !source->height ||
        (source->x | source->z | source->width | source->height) % step) return false;
    unsigned width = source->width / step, height = source->height / step;
    uint8_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) return false;
    unsigned count = step * step;
    for (unsigned z = 0; z < height; ++z)
        for (unsigned x = 0; x < width; ++x) {
            unsigned sum[3] = {0};
            const uint8_t *src = source->rgba + ((size_t)z * step * source->width + x * step) * 4;
            for (unsigned j = 0; j < step; ++j) {
                const uint8_t *p = src + (size_t)j * source->width * 4;
                for (unsigned i = 0; i < step; ++i, p += 4)
                    for (unsigned c = 0; c < 3; ++c) sum[c] += filter->linear[p[c]];
            }
            uint8_t *out = pixels + ((size_t)z * width + x) * 4;
            for (unsigned c = 0; c < 3; ++c) out[c] = filter->srgb[(sum[c] + count / 2) / count];
            out[3] = 255;
        }
    *result = (LiveRectangle){pixels, source->x / step, source->z / step, width, height};
    return true;
}
