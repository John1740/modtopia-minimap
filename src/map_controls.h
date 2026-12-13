/* SPDX-License-Identifier: MIT */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <modtopia/modtopia.h>

enum {
    MAP_PAN_BUTTONS = MT_PAD_LEFT | MT_PAD_RIGHT | MT_PAD_UP | MT_PAD_DOWN,
    MAP_SHOULDERS = MT_PAD_L | MT_PAD_R,
    MAP_ACTION_BUTTONS = MAP_PAN_BUTTONS | MAP_SHOULDERS | MT_PAD_B | MT_PAD_X | MT_PAD_Y
};

#define MAP_STICK_DEAD_ZONE .2f

typedef struct {
    float x, z, zoom;
    bool fit, centre;
} MapMotion;

static inline bool map_shortcut_pressed(uint32_t buttons, uint32_t previous) {
    return (buttons & MAP_SHOULDERS) == MAP_SHOULDERS &&
           (previous & MAP_SHOULDERS) != MAP_SHOULDERS;
}

static inline MapMotion map_pad_motion(const MtPad *pad, uint32_t pressed, bool opening_chord) {
    unsigned buttons = pad->buttons;
    float x = (int)!!(buttons & MT_PAD_RIGHT) - (int)!!(buttons & MT_PAD_LEFT);
    float z = (int)!!(buttons & MT_PAD_DOWN) - (int)!!(buttons & MT_PAD_UP);
    /* The D-pad and the right stick pan (the host's camera keys reach the map
       through the right stick); the left stick stays with the player, so they
       can walk while the map is open. Stick up is +y, the map's up is -z. */
    float sx = pad->rx / 32767.0f, sz = -pad->ry / 32767.0f;
    float tilt = sqrtf(sx * sx + sz * sz);
    if (tilt > MAP_STICK_DEAD_ZONE) {
        float scale = fminf(1.0f, (tilt - MAP_STICK_DEAD_ZONE) / (1.0f - MAP_STICK_DEAD_ZONE)) / tilt;
        x += sx * scale;
        z += sz * scale;
    }
    float length = sqrtf(x * x + z * z);
    if (length > 1.0f) {
        x /= length;
        z /= length;
    }
    float zoom = opening_chord ? 0
        : (int)!!(buttons & MT_PAD_R) - (int)!!(buttons & MT_PAD_L);
    return (MapMotion){x, z, zoom, (pressed & MT_PAD_X) != 0, (pressed & MT_PAD_Y) != 0};
}

/* Keep the view inside the captured area at the current zoom. */
static inline void map_clamp(float center[2], float zoom, float span) {
    float low = (1.0f - span) * .5f + .5f * span / zoom;
    for (unsigned i = 0; i < 2; ++i) center[i] = fminf(1 - low, fmaxf(low, center[i]));
}

static inline void map_move(float center[2], float *zoom, float span, MapMotion motion, float dt) {
    if (motion.fit) {
        *zoom = 1.0f;
        center[0] = center[1] = .5f;
        return;
    }
    dt = fmaxf(0, fminf(.05f, dt));
    *zoom = fminf(12.0f, fmaxf(1.0f, *zoom * expf(motion.zoom * 2.0f * dt)));
    float step = span * .8f * dt / *zoom;
    center[0] += motion.x * step;
    center[1] += motion.z * step;
    map_clamp(center, *zoom, span);
}
