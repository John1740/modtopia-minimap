/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_ATLAS_IO_H
#define MINIMAP_ATLAS_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#ifdef _WIN32
#include <wchar.h>
typedef wchar_t AtlasPath;
#else
typedef char AtlasPath;
#endif

enum { ATLAS_PATH = 4096 };

bool atlas_rom_path(AtlasPath path[ATLAS_PATH]);
bool atlas_path_join(AtlasPath out[ATLAS_PATH], const AtlasPath *directory, const char *name);
bool atlas_path_is_directory(const AtlasPath *path);
FILE *atlas_open_read(const AtlasPath *path);
int atlas_seek(FILE *file, int64_t offset, int origin);
int64_t atlas_tell(FILE *file);
FILE *atlas_cache_read(void);
bool atlas_cache_write(const uint8_t *bytes, size_t size);
uint8_t *generate_game_atlas(const AtlasPath *override_path, size_t *, unsigned *, unsigned *);

#endif
