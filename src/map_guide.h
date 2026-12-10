/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <modtopia/modtopia.h>

int map_guide_init(const MtHost *host, MtMod *mod, uint64_t base);
void map_guide_update(bool visible, uint64_t frame);
bool map_guide_controls_shown(void);
