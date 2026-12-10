/* SPDX-License-Identifier: MIT */
#pragma once

#include <modtopia/modtopia.h>
#include <stdbool.h>

static inline bool optional_render_resource_missing(const MtHost *host, uint64_t wrapper) {
    uint64_t holder, resource;
    if (!wrapper || wrapper > UINT64_MAX - 0x30 ||
        host->mem_read(wrapper + 0x28, &holder, sizeof holder) != MT_OK) return false;
    if (!holder) return true;
    return holder <= UINT64_MAX - 0x10 &&
           host->mem_read(holder + 8, &resource, sizeof resource) == MT_OK && !resource;
}
