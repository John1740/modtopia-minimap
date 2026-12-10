/*
 * MIT License
 *
 * Copyright (c) 2026 pkreader contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
/*
 * pkicons: _DOK object databases (SPEC2 F), icon key lookup (SPEC2 G, SPEC3 S2), sprite tables
 * (SPEC3 S1) and GT1G texture page decoding (SPEC2 H, SPEC3 S3). Builds on pkreader. Depends on the C library, pkreader and
 * vendor/bcdec.h (MIT).
 */
#ifndef PKICONS_H
#define PKICONS_H

#include <stddef.h>
#include <stdint.h>

#include "pkreader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Extra informational result code: key / object / asset id not present. */
enum { PK_NOTFOUND = 4 };

/* ---------------------------------------------------------------- F1 _DOK parser */
#define PK_DOK_TYPE_HASH 0x20a6a0bbu

typedef struct {
    uint32_t value_type;  /* F1 */
    uint32_t value_count;
    uint32_t name_hash;
    const uint8_t *values; /* value_count values of pk_dok_value_size(value_type) bytes */
} pk_dok_field;

typedef struct {
    uint32_t object_id;
    uint32_t type_hash;
    uint32_t field_count;
    const uint8_t *field_table; /* field_count x 12 bytes */
    const uint8_t *values;      /* packed values of all fields */
    size_t values_len;          /* bytes of values inside the object */
} pk_dok_object;

/* Size in bytes of one value of the given F1 value type, or 0 if unknown. */
size_t pk_dok_value_size(uint32_t value_type);

/* Callback per object. Return non-zero to stop the walk (the value is returned). */
typedef int (*pk_dok_visit)(void *ctx, const pk_dok_object *obj);

typedef struct {
    uint32_t objects;          /* objects walked */
    uint32_t skipped_unknown;  /* objects skipped because of a value type of unknown size */
    uint32_t object_count;       /* F1 header +0x10 */
    uint32_t payload_size_field; /* F1 header +0x18 */
    size_t end_offset;           /* offset just after the last object */
} pk_dok_info;

/* Walk a _DOK payload. Every object is bounds-checked before the callback sees it.
 * Returns PK_OK, PK_EFORMAT, or the callback's non-zero value. */
int pk_dok_walk(const uint8_t *p, size_t n, pk_dok_visit visit, void *ctx, pk_dok_info *info);

/* Field k of an object (bounds-checked; values pointer set). */
int pk_dok_field_at(const pk_dok_object *obj, uint32_t k, pk_dok_field *f);
/* First field with the given name hash; PK_NOTFOUND if absent. */
int pk_dok_find_field(const pk_dok_object *obj, uint32_t name_hash, pk_dok_field *f);

/* ---------------------------------------------------------------- G icon lookup */
/* G2 key hash. */
uint32_t pk_icon_key(const char *name);

typedef struct pk_icons pk_icons;

typedef struct {
    uint32_t dok_records;       /* root.rdb records of type 0x20a6a0bb */
    uint32_t dok_ok;            /* decoded and parsed */
    uint32_t dok_missing;       /* .fdata not installed */
    uint32_t dok_failed;        /* unsupported / read or parse error */
    uint32_t dok_end_not_eof;   /* last object does not end at the end of the payload */
    uint32_t dok_psize_is_len;  /* header +0x18 == payload length */
    uint32_t dok_psize_is_body; /* header +0x18 == payload length - header size */
    uint32_t objects;
    uint32_t skipped_unknown;
    uint32_t catalogs;
    uint32_t catalog_bad;       /* catalog objects whose key / binding lists are unusable */
    uint32_t catalog_entries;
    uint32_t dup_keys;          /* keys present in more than one catalog entry */
    uint32_t bindings;
    uint32_t dup_bindings;      /* binding object ids defined more than once */
    uint32_t bindings_sprite;   /* binding objects with a non-zero sprite table id (S1) */
} pk_icons_stats;

/* Build the catalog and binding index from all _DOK records of the asset store. */
int pk_icons_build(pk_icons **out, pk_assets *s, pk_icons_stats *stats);
void pk_icons_free(pk_icons *ix);

typedef struct {
    uint32_t key;
    uint32_t catalog_id;      /* G3 / S2 winning catalog */
    uint32_t binding_id;      /* G3 binding object id for the key */
    uint32_t texture_id;      /* G4 texture asset id (0 if unresolved) */
    uint32_t sprite_table_id; /* S1 sprite table asset id (0 if none in the chain) */
    uint32_t steps;           /* G4 links followed to the texture binding */
    uint32_t sprite_steps;    /* links followed to the binding that gave sprite_table_id */
    uint32_t candidates;      /* catalog entries holding this key (> 1: S2 tie-break applied) */
} pk_icon_ref;

/* G3/S2 + G4 + S1. Returns PK_NOTFOUND if the key is in no catalog (ref->catalog_id = 0);
 * PK_OK when a texture asset id was found (sprite_table_id may still be 0); PK_MISSING if a
 * binding object in the chain is not in any installed _DOK; PK_EFORMAT for a broken chain
 * (no texture, loop, too long). S1: the sprite table id comes from the binding that holds the
 * texture id; if that one has 0 (or no such field), from the first binding of the chain (in
 * chain order, from the catalog's binding on, including links after the texture binding)
 * that has a non-zero one. */
int pk_icons_lookup(const pk_icons *ix, uint32_t key, pk_icon_ref *ref);

/* G5: index of the root.rdb record with this asset id; PK_NOTFOUND if none. */
int pk_icons_asset_index(const pk_icons *ix, uint32_t asset_id, size_t *index);

/* ---------------------------------------------------------------- S1 sprite tables */
#define PK_SPRITE_TYPE_HASH 0xf20de437u
#define PK_SPRITE_ROW 104
#define PK_SPRITE_NAME_MAX 64

typedef struct {
    uint32_t row;                       /* row index in the table */
    char name[PK_SPRITE_NAME_MAX + 1];  /* NUL-terminated copy of the 64-byte name field */
    uint32_t page;                      /* texture index inside the GT1G file */
    float corner[8];                    /* u0 v0 u1 v1 u2 v2 u3 v3 as stored */
    float u0, v0, u1, v1;               /* min u, min v, max u, max v over the 4 corners */
} pk_sprite;

/* Validate a sprite table payload (u32 count, count rows of 104 bytes, size exactly
 * 4 + 104 * count) and return the row count. */
int pk_sprite_table_count(const uint8_t *p, size_t n, uint32_t *count);
/* Row i. PK_EFORMAT if a corner is not a finite value in [0, 1]. */
int pk_sprite_table_row(const uint8_t *p, size_t n, uint32_t i, pk_sprite *out);
/* First row whose name equals name exactly (compared over the 64-byte field; a name longer
 * than 64 bytes never matches). PK_NOTFOUND if none. */
int pk_sprite_table_find(const uint8_t *p, size_t n, const char *name, pk_sprite *out);

/* ---------------------------------------------------------------- H GT1G / S3 pages */
#define PK_GT1G_TYPE_HASH 0xafbec60cu

typedef struct {
    char version[5];
    uint32_t file_size;
    uint32_t header_size;
    uint32_t texture_count;
    uint32_t texture_index; /* the texture (page) described below */
    uint32_t mip_count;
    uint32_t format;        /* format code */
    uint32_t width, height; /* mip 0 */
    uint32_t ext_size;
    size_t descriptor_offset; /* header size + offset[texture_index] */
    size_t pixel_offset;      /* offset of mip 0 pixel data in the payload */
    size_t pixel_end;         /* S3: next descriptor (in file order) or end of file */
} pk_gt1g_info;

/* Parse the GT1G header and the descriptor of texture `index` (H1, S3; index < count). */
int pk_gt1g_parse_texture(const uint8_t *p, size_t n, uint32_t index, pk_gt1g_info *info);
/* Decode texture `index`, mip 0, to RGBA8 (H2-H4, S3). *rgba is malloc'ed (width*height*4).
 * Every block read stays inside [pixel_offset, pixel_end). Returns PK_UNSUPPORTED for formats
 * other than 0x62 (BC3) / 0x66 (BC7); info is filled whenever the descriptor parses. */
int pk_gt1g_decode_texture(const uint8_t *p, size_t n, uint32_t index, pk_gt1g_info *info,
                           uint8_t **rgba, size_t *rgba_len);

/* Texture 0 shorthands (SPEC2 behaviour). */
int pk_gt1g_parse(const uint8_t *p, size_t n, pk_gt1g_info *info);
int pk_gt1g_decode(const uint8_t *p, size_t n, pk_gt1g_info *info, uint8_t **rgba, size_t *rgba_len);

/* Minimal PNG writer (RGBA8, stored deflate blocks). */
int pk_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif
#endif
