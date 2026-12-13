/* SPDX-License-Identifier: MIT */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../src/map_controls.h"
#include <assert.h>
#include <stdio.h>

static int near(float a, float b) { return fabsf(a - b) < 1e-5f; }

int main(void) {
    /* Y presses centre, X presses fit; both only on the press, not while held. */
    MtPad pad = {.buttons = MT_PAD_Y};
    MapMotion m = map_pad_motion(&pad, MT_PAD_Y, false);
    assert(m.centre && !m.fit);
    m = map_pad_motion(&pad, 0, false);
    assert(!m.centre);
    assert(MAP_ACTION_BUTTONS & MT_PAD_Y);

    /* The left stick is the player's: it never pans the map, the D-pad does. */
    pad = (MtPad){.lx = 32767, .ly = 32767};
    m = map_pad_motion(&pad, 0, false);
    assert(m.x == 0 && m.z == 0);
    assert(!(MAP_ACTION_BUTTONS & MT_PAD_LSTICK));
    pad = (MtPad){.buttons = MT_PAD_LEFT | MT_PAD_UP};
    m = map_pad_motion(&pad, 0, false);
    assert(near(m.x, -.7071068f) && near(m.z, -.7071068f));

    /* The right stick pans too: full tilt is full speed, stick up is map up,
       a small tilt is ignored, and the D-pad plus the stick never go faster. */
    pad = (MtPad){.rx = 32767};
    m = map_pad_motion(&pad, 0, false);
    assert(near(m.x, 1) && near(m.z, 0));
    pad = (MtPad){.ry = 32767};
    m = map_pad_motion(&pad, 0, false);
    assert(near(m.x, 0) && near(m.z, -1));
    pad = (MtPad){.rx = 3000, .ry = -3000};
    m = map_pad_motion(&pad, 0, false);
    assert(m.x == 0 && m.z == 0);
    pad = (MtPad){.buttons = MT_PAD_RIGHT, .rx = 32767};
    m = map_pad_motion(&pad, 0, false);
    assert(near(m.x, 1) && near(m.z, 0));
    pad = (MtPad){.buttons = MT_PAD_DOWN, .rx = 32767};
    m = map_pad_motion(&pad, 0, false);
    assert(near(m.x * m.x + m.z * m.z, 1));

    /* Centring clamps to the nearest view that stays inside the captured area. */
    float c[2] = {.02f, .5f};
    map_clamp(c, 1.0f, 1.0f);            /* whole map visible: only the middle fits */
    assert(near(c[0], .5f) && near(c[1], .5f));
    c[0] = .02f; c[1] = .97f;
    map_clamp(c, 4.0f, 1.0f);            /* a quarter visible: edges stop at 1/8 */
    assert(near(c[0], .125f) && near(c[1], .875f));
    c[0] = .3f; c[1] = .6f;
    map_clamp(c, 4.0f, 1.0f);            /* already inside: unchanged */
    assert(near(c[0], .3f) && near(c[1], .6f));
    c[0] = .3f; c[1] = .5f;
    map_clamp(c, 1.0f, .5f);             /* captured area is half the texture */
    assert(near(c[0], .5f));

    /* map_move keeps its old behaviour. */
    float centre[2] = {.5f, .5f}, zoom = 1;
    map_move(centre, &zoom, 1, (MapMotion){0, 0, 1, false, false}, .05f);
    assert(zoom > 1);
    map_move(centre, &zoom, 1, (MapMotion){0, 0, 0, true, false}, .05f);
    assert(zoom == 1 && centre[0] == .5f);
    puts("Full-map controls: Y centre, D-pad and right-stick panning, clamped centring: PASS");
    return 0;
}
