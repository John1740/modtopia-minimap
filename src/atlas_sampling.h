#ifndef LIVE_ATLAS_SAMPLING_H
#define LIVE_ATLAS_SAMPLING_H

#include <stdint.h>

static unsigned sampling_min(unsigned a, unsigned b) { return a < b ? a : b; }
static unsigned sampling_max(unsigned a, unsigned b) { return a > b ? a : b; }

/* Filter in premultiplied alpha so transparent padding does not darken the art. */
static void sample_area(const uint8_t *image, unsigned stride, unsigned sw, unsigned sh,
                        unsigned dw, unsigned dh, unsigned x, unsigned y, uint8_t out[4]) {
    const unsigned left = x * sw, right = left + sw;
    const unsigned top = y * sh, bottom = top + sh;
    unsigned alpha = 0, rgb[3] = {0};
    for (unsigned sy = top / dh; sy * dh < bottom; ++sy) {
        unsigned wy = sampling_min(bottom, (sy + 1) * dh) - sampling_max(top, sy * dh);
        for (unsigned sx = left / dw; sx * dw < right; ++sx) {
            unsigned wx = sampling_min(right, (sx + 1) * dw) - sampling_max(left, sx * dw);
            const uint8_t *p = image + (sy * stride + sx) * 4;
            unsigned weight = wx * wy * p[3];
            alpha += weight;
            for (unsigned c = 0; c < 3; ++c) rgb[c] += p[c] * weight;
        }
    }
    out[3] = (uint8_t)((alpha + sw * sh / 2) / (sw * sh));
    for (unsigned c = 0; c < 3; ++c)
        out[c] = alpha ? (uint8_t)((rgb[c] + alpha / 2) / alpha) : 0;
}

#endif
