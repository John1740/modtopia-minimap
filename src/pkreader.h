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
 * pkreader: readers for the LI_C0_R.IDX / LD_C0_R.BIN numbered archive (SPEC section A)
 * and the motor_asset_re root.rdx / root.rdb / *.fdata asset store (SPEC section B).
 * Depends only on the C library and vendor/inflate.c (atlas_inflate).
 */
#ifndef PKREADER_H
#define PKREADER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Result codes. PK_OK and the "status" codes PK_EMPTY / PK_MISSING / PK_UNSUPPORTED are
 * informational; everything else is an error. */
enum {
    PK_OK = 0,
    PK_EMPTY = 1,        /* IDX entry has no data */
    PK_MISSING = 2,      /* asset lives in a .fdata that is not installed */
    PK_UNSUPPORTED = 3,  /* locator kind not decoded (flags != 0x04) */
    PK_EARG = -1,        /* bad argument / index out of range */
    PK_EIO = -2,         /* open / seek / read failure */
    PK_ENOMEM = -3,
    PK_EFORMAT = -4,     /* malformed or inconsistent data */
    PK_EBUFFER = -5,     /* caller buffer too small (see *needed) */
    PK_EINFLATE = -6     /* zlib/DEFLATE stream failed to decode or check */
};

const char *pk_strerror(int code);

/* FNV-1a 64-bit. */
uint64_t pk_fnv1a64(const uint8_t *p, size_t n);

/* ------------------------------------------------------------ file access */
/* Caller-supplied file access. Paths are relative to the game root (the romfs folder) and use
 * '/' separators, e.g. "LI_C0_R.IDX" or
 * "motor_asset_re/KIDS_PLATFORM_OUNCE/MountPoint_2/0x0123abcd.fdata".
 *   open : return a file handle and set *size, or return NULL if the file is absent/unreadable.
 *   read : read exactly n bytes at offset into buf; return 0 on success, non-zero on failure.
 *   close: release a handle returned by open.
 * The library copies the struct; ctx must stay valid until every handle opened with it is
 * closed. The library bounds-checks every offset/size against the size reported by open, so
 * read is never asked for bytes beyond it. Handles are used from one thread at a time. */
typedef struct pk_io {
    void *ctx;
    void *(*open)(void *ctx, const char *relpath, uint64_t *size);
    int (*read)(void *ctx, void *file, uint64_t offset, void *buf, size_t n);
    void (*close)(void *ctx, void *file);
} pk_io;

/* Default stdio implementation. root_dir = game root; NULL or "" means relpath is used as given
 * (relative to the current directory, or absolute). Returns NULL on out of memory.
 * Free with pk_io_stdio_free after every archive/asset store using it is closed. */
pk_io *pk_io_stdio(const char *root_dir);
void pk_io_stdio_free(pk_io *io);

/* ------------------------------------------------------------ archive (A) */
typedef struct pk_archive pk_archive;

/* Open the IDX/BIN pair through io (e.g. idx_rel = "LI_C0_R.IDX", bin_rel = "LD_C0_R.BIN"). */
int pk_archive_open_io(pk_archive **out, const pk_io *io, const char *idx_rel, const char *bin_rel);
/* Convenience: stdio paths, used as given. */

typedef struct {
    uint64_t offset;      /* A1 +0x00 */
    uint64_t raw_size;    /* A1 +0x08 */
    uint64_t stored_size; /* A1 +0x10 */
    uint64_t compressed;  /* A1 +0x18 (non-zero = compressed) */
} pk_idx_entry;

int pk_archive_open(pk_archive **out, const char *idx_path, const char *bin_path);
void pk_archive_close(pk_archive *a);
size_t pk_archive_count(const pk_archive *a);
int pk_archive_entry(const pk_archive *a, size_t i, pk_idx_entry *e);
/* Decode entry i into buf (capacity cap). On PK_OK, *out_len = bytes written.
 * Returns PK_EMPTY for empty entries, PK_EBUFFER if cap < raw size (*out_len = raw size). */
int pk_archive_read(pk_archive *a, size_t i, uint8_t *buf, size_t cap, size_t *out_len);

/* ------------------------------------------------------------ assets (B) */
typedef struct pk_assets pk_assets;

typedef struct {
    uint32_t asset_id;     /* B2 +0x24 */
    uint32_t type_hash;    /* B2 +0x28 */
    uint32_t raw_size;     /* B2 +0x18 */
    uint8_t loc_kind;      /* locator byte 0 (1 in all known data) */
    uint8_t loc_flags;     /* locator byte 1 */
    uint32_t loc_offset;   /* locator bytes 2..5 */
    uint32_t loc_size;     /* locator bytes 6..9 */
    uint16_t rdx_index;    /* locator bytes 10..11 */
    uint64_t rdb_offset;   /* position of this record inside root.rdb */
} pk_asset_record;

/* Open the asset store through io. asset_dir_rel = folder holding root.rdx / root.rdb relative
 * to the io root, e.g. "motor_asset_re/KIDS_PLATFORM_OUNCE" ("" = the io root itself).
 * .fdata files are opened lazily as "<asset_dir_rel>/[MountPoint_<n>/]0x%08x.fdata". */
int pk_assets_open_io(pk_assets **out, const pk_io *io, const char *asset_dir_rel);
/* Convenience: stdio, root_dir = folder holding root.rdx / root.rdb
 * (e.g. .../motor_asset_re/KIDS_PLATFORM_OUNCE). */
int pk_assets_open(pk_assets **out, const char *root_dir);
void pk_assets_close(pk_assets *s);
size_t pk_assets_count(const pk_assets *s);
int pk_assets_record(const pk_assets *s, size_t i, pk_asset_record *r);
/* Decode record i. Returns PK_OK, PK_MISSING, PK_UNSUPPORTED or an error.
 * PK_EBUFFER if cap < raw size (*out_len = raw size). */
int pk_assets_read(pk_assets *s, size_t i, uint8_t *buf, size_t cap, size_t *out_len);

#ifdef __cplusplus
}
#endif
#endif
