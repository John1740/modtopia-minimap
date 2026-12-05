/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_CANVAS_H
#define MINIMAP_CANVAS_H
#include <modtopia/modtopia.h>
#include <stdbool.h>

typedef struct CanvasSelection {
    uint64_t owner, manager, reference, birth, registration;
    unsigned player;
} CanvasSelection;

int canvas_init(const MtHost *host, MtMod *mod, uint64_t base);
CanvasSelection canvas_update(uint64_t widget, bool wanted, bool may_open, uint64_t frame);
bool canvas_same(CanvasSelection selection);
bool canvas_current(CanvasSelection selection);
void canvas_reset(uint64_t owner, uint64_t caller, bool direct);
void canvas_request(bool enqueue, bool inactive);
void canvas_request_unknown(void);
void canvas_dump(bool requested, bool available, bool active, CanvasSelection selection);

void canvas_health(uint64_t frame,bool wanted);

#endif


