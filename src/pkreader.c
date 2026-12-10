/*
 * MIT License - see pkreader.h for the full notice.
 *
 * Implementation notes: every rule below is tagged with the SPEC.txt item it comes from.
 */
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "pkreader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* vendor/inflate.c */
int atlas_inflate(const uint8_t *in, size_t inn, uint8_t *out, size_t outn);

/* Largest single allocation / decoded object we accept (defence against bogus sizes). */
#define PK_MAX_ALLOC ((uint64_t)1 << 30)

/* ------------------------------------------------------------ helpers */
const char *pk_strerror(int code) {
    switch (code) {
    case PK_OK: return "ok";
    case PK_EMPTY: return "empty";
    case PK_MISSING: return "missing";
    case PK_UNSUPPORTED: return "unsupported";
    case PK_EARG: return "bad argument";
    case PK_EIO: return "i/o error";
    case PK_ENOMEM: return "out of memory";
    case PK_EFORMAT: return "malformed data";
    case PK_EBUFFER: return "buffer too small";
    case PK_EINFLATE: return "inflate failed";
    default: return "unknown error";
    }
}

uint64_t pk_fnv1a64(const uint8_t *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + (a - 1)) & ~(a - 1); }

/* ------------------------------------------------------------ default stdio pk_io */
static int f_seek(FILE *f, uint64_t off) {
    if (off > (uint64_t)INT64_MAX) return -1;
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}

static int f_size(FILE *f, uint64_t *size) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END)) return -1;
    long long s = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END)) return -1;
    long long s = (long long)ftello(f);
#endif
    if (s < 0) return -1;
    *size = (uint64_t)s;
    return 0;
}

static void *stdio_open(void *ctx, const char *relpath, uint64_t *size) {
    const char *root = (const char *)ctx;
    if (!relpath || !size) return NULL;
    FILE *f;
    if (root && root[0]) {
        size_t lr = strlen(root), lp = strlen(relpath);
        char *p = (char *)malloc(lr + 1 + lp + 1);
        if (!p) return NULL;
        memcpy(p, root, lr);
        p[lr] = '/';
        memcpy(p + lr + 1, relpath, lp + 1);
        f = fopen(p, "rb");
        free(p);
    } else {
        f = fopen(relpath, "rb");
    }
    if (!f) return NULL;
    if (f_size(f, size)) {
        fclose(f);
        return NULL;
    }
    return f;
}

static int stdio_read(void *ctx, void *file, uint64_t offset, void *buf, size_t n) {
    (void)ctx;
    FILE *f = (FILE *)file;
    if (!f || f_seek(f, offset)) return -1;
    if (n && fread(buf, 1, n, f) != n) return -1;
    return 0;
}

static void stdio_close(void *ctx, void *file) {
    (void)ctx;
    if (file) fclose((FILE *)file);
}

pk_io *pk_io_stdio(const char *root_dir) {
    pk_io *io = (pk_io *)calloc(1, sizeof *io);
    if (!io) return NULL;
    if (root_dir && root_dir[0]) {
        size_t rl = strlen(root_dir);
        while (rl > 1 && (root_dir[rl - 1] == '/' || root_dir[rl - 1] == '\\')) rl--;
        char *r = (char *)malloc(rl + 1);
        if (!r) {
            free(io);
            return NULL;
        }
        memcpy(r, root_dir, rl);
        r[rl] = 0;
        io->ctx = r;
    }
    io->open = stdio_open;
    io->read = stdio_read;
    io->close = stdio_close;
    return io;
}

void pk_io_stdio_free(pk_io *io) {
    if (!io) return;
    free(io->ctx);
    free(io);
}

/* ------------------------------------------------------------ io helpers */
static int io_valid(const pk_io *io) { return io && io->open && io->read && io->close; }

static int io_read_at(const pk_io *io, void *f, uint64_t size, uint64_t off, void *dst, size_t n) {
    if (off > size || (uint64_t)n > size - off) return PK_EFORMAT; /* never read past the file */
    if (n == 0) return PK_OK;
    return io->read(io->ctx, f, off, dst, n) == 0 ? PK_OK : PK_EIO;
}

/* "<a>/<b>", or just b when a is empty. */
static char *path_join(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *p = (char *)malloc(la + 1 + lb + 1);
    if (!p) return NULL;
    if (la == 0) {
        memcpy(p, b, lb + 1);
        return p;
    }
    memcpy(p, a, la);
    p[la] = '/';
    memcpy(p + la + 1, b, lb + 1);
    return p;
}

/* Grow *buf to at least need bytes. */
static int grow(uint8_t **buf, size_t *cap, uint64_t need) {
    if (need > PK_MAX_ALLOC) return PK_EFORMAT;
    if (need <= *cap) return PK_OK;
    size_t n = (size_t)need;
    uint8_t *p = (uint8_t *)realloc(*buf, n ? n : 1);
    if (!p) return PK_ENOMEM;
    *buf = p;
    *cap = n;
    return PK_OK;
}

/* Read a whole small file into memory. PK_MISSING if io->open returns NULL. */
static int read_file(const pk_io *io, const char *rel, uint64_t limit, uint8_t **out, size_t *out_n) {
    *out = NULL;
    *out_n = 0;
    uint64_t sz = 0;
    void *f = io->open(io->ctx, rel, &sz);
    if (!f) return PK_MISSING;
    int rc = PK_OK;
    uint8_t *p = NULL;
    if (sz > limit) rc = PK_EFORMAT;
    if (rc == PK_OK) {
        p = (uint8_t *)malloc(sz ? (size_t)sz : 1);
        if (!p) rc = PK_ENOMEM;
        else rc = io_read_at(io, f, sz, 0, p, (size_t)sz);
    }
    io->close(io->ctx, f);
    if (rc != PK_OK) {
        free(p);
        return rc;
    }
    *out = p;
    *out_n = (size_t)sz;
    return PK_OK;
}

static uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) {
            a += *p++;
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    return (b << 16) | a;
}

/* RFC 1950 zlib stream of exactly n bytes: 2-byte header, raw DEFLATE, 4-byte big-endian
 * Adler-32. Inflates to exactly outn bytes (A3, B3). The header is checked and skipped and the
 * rest is handed to atlas_inflate (BRIEF); the Adler-32 trailer is verified (RFC 1950). */
static int inflate_zlib(const uint8_t *in, size_t n, uint8_t *out, size_t outn) {
    if (n < 2 + 4) return PK_EINFLATE;
    uint8_t cmf = in[0], flg = in[1];
    if ((cmf & 0x0f) != 8 || (cmf >> 4) > 7) return PK_EINFLATE;
    if ((((unsigned)cmf << 8) | flg) % 31u) return PK_EINFLATE;
    if (flg & 0x20) return PK_EINFLATE; /* preset dictionary not supported */
    if (atlas_inflate(in + 2, n - 2, out, outn) != 0) return PK_EINFLATE;
    const uint8_t *t = in + n - 4;
    uint32_t want = ((uint32_t)t[0] << 24) | ((uint32_t)t[1] << 16) | ((uint32_t)t[2] << 8) | t[3];
    if (adler32(out, outn) != want) return PK_EINFLATE;
    return PK_OK;
}

/* ============================================================ A: IDX + BIN */
struct pk_archive {
    pk_io io;          /* copy of the caller's io */
    pk_io *owned_io;   /* stdio io created by pk_archive_open, freed on close */
    void *bin;
    uint64_t bin_size;
    size_t count;
    pk_idx_entry *ent;
    uint8_t *scratch;
    size_t scratch_cap;
};

int pk_archive_open_io(pk_archive **out, const pk_io *io, const char *idx_rel, const char *bin_rel) {
    if (!out || !io_valid(io) || !idx_rel || !bin_rel) return PK_EARG;
    *out = NULL;
    uint8_t *idx;
    size_t n;
    int rc = read_file(io, idx_rel, (uint64_t)32 << 24, &idx, &n);
    if (rc == PK_MISSING) rc = PK_EIO;
    if (rc != PK_OK) return rc;
    /* A1: array of 32-byte records */
    if (n % 32) {
        free(idx);
        return PK_EFORMAT;
    }
    pk_archive *a = (pk_archive *)calloc(1, sizeof *a);
    if (!a) {
        free(idx);
        return PK_ENOMEM;
    }
    a->io = *io;
    a->count = n / 32;
    a->ent = (pk_idx_entry *)calloc(a->count ? a->count : 1, sizeof *a->ent);
    if (!a->ent) {
        free(idx);
        free(a);
        return PK_ENOMEM;
    }
    for (size_t i = 0; i < a->count; i++) {
        const uint8_t *r = idx + i * 32;
        a->ent[i].offset = rd64(r + 0x00);
        a->ent[i].raw_size = rd64(r + 0x08);
        a->ent[i].stored_size = rd64(r + 0x10);
        a->ent[i].compressed = rd64(r + 0x18);
    }
    free(idx);
    a->bin = a->io.open(a->io.ctx, bin_rel, &a->bin_size);
    if (!a->bin) {
        pk_archive_close(a);
        return PK_EIO;
    }
    *out = a;
    return PK_OK;
}

int pk_archive_open(pk_archive **out, const char *idx_path, const char *bin_path) {
    if (!out || !idx_path || !bin_path) return PK_EARG;
    *out = NULL;
    pk_io *io = pk_io_stdio(NULL);
    if (!io) return PK_ENOMEM;
    int rc = pk_archive_open_io(out, io, idx_path, bin_path);
    if (rc != PK_OK) {
        pk_io_stdio_free(io);
        return rc;
    }
    (*out)->owned_io = io;
    return PK_OK;
}

void pk_archive_close(pk_archive *a) {
    if (!a) return;
    if (a->bin) a->io.close(a->io.ctx, a->bin);
    free(a->ent);
    free(a->scratch);
    pk_io_stdio_free(a->owned_io);
    free(a);
}

size_t pk_archive_count(const pk_archive *a) { return a ? a->count : 0; }

int pk_archive_entry(const pk_archive *a, size_t i, pk_idx_entry *e) {
    if (!a || !e || i >= a->count) return PK_EARG;
    *e = a->ent[i];
    return PK_OK;
}

/* A2/A3: decode a compressed entry held in src[0..n) into out[0..raw). */
static int decode_blocks(const uint8_t *src, uint64_t n, uint8_t *out, uint64_t raw) {
    if (n < 12) return PK_EFORMAT;
    uint32_t bs = rd32(src + 0), cnt = rd32(src + 4), total = rd32(src + 8);
    if (bs < 0x10000 || bs > 0x200000) return PK_EFORMAT;          /* A2 block size range */
    if ((uint64_t)total != raw) return PK_EFORMAT;                  /* A2 total raw size */
    if (cnt != (uint32_t)(((uint64_t)total + bs - 1) / bs)) return PK_EFORMAT;
    uint64_t hdr = align_up(12 + 4 * (uint64_t)cnt, 0x80);          /* A2 header length */
    if (hdr > n) return PK_EFORMAT;
    uint64_t pos = hdr;
    for (uint32_t b = 0; b < cnt; b++) {
        uint32_t bst = rd32(src + 12 + 4 * (uint64_t)b);
        uint32_t rawlen = bs;                                       /* A2 raw length of block */
        if (b == cnt - 1) rawlen = (total % bs) ? (total % bs) : bs;
        uint64_t outoff = (uint64_t)b * bs;
        if (outoff + rawlen > raw) return PK_EFORMAT;
        if (pos > n || bst > n - pos) return PK_EFORMAT;
        const uint8_t *blk = src + pos;
        if (bst == rawlen) {                                        /* A2 stored block */
            memcpy(out + outoff, blk, rawlen);
        } else if (bst < rawlen) {                                  /* A2/A3 zlib block */
            if (bst < 4) return PK_EFORMAT;
            uint32_t zl = rd32(blk);
            if (zl > bst - 4) return PK_EFORMAT;
            int rc = inflate_zlib(blk + 4, zl, out + outoff, rawlen);
            if (rc != PK_OK) return rc;
        } else {
            /* A2: the game skips such a block, leaving its output undefined; reject it. */
            return PK_EFORMAT;
        }
        pos = align_up(pos + bst, 0x80);                            /* A2 next block */
    }
    return PK_OK;
}

int pk_archive_read(pk_archive *a, size_t i, uint8_t *buf, size_t cap, size_t *out_len) {
    if (!a || !out_len || i >= a->count || (!buf && cap)) return PK_EARG;
    *out_len = 0;
    const pk_idx_entry *e = &a->ent[i];
    /* Empty = nothing stored. A compressed entry may legitimately declare raw size 0 with a
     * 0x80-byte header of zero blocks (A2); that decodes to 0 bytes and is "ok". */
    if (e->stored_size == 0) return e->raw_size == 0 ? PK_EMPTY : PK_EFORMAT;
    if (e->raw_size > PK_MAX_ALLOC) return PK_EFORMAT;
    *out_len = (size_t)e->raw_size;
    if (cap < e->raw_size) return PK_EBUFFER;
    if (e->offset > a->bin_size || e->stored_size > a->bin_size - e->offset) return PK_EFORMAT;
    if (!e->compressed) {
        /* A1/A3: stored entries need no work; stored size must equal raw size. */
        if (e->stored_size != e->raw_size) return PK_EFORMAT;
        return io_read_at(&a->io, a->bin, a->bin_size, e->offset, buf, (size_t)e->raw_size);
    }
    int rc = grow(&a->scratch, &a->scratch_cap, e->stored_size);
    if (rc != PK_OK) return rc;
    rc = io_read_at(&a->io, a->bin, a->bin_size, e->offset, a->scratch, (size_t)e->stored_size);
    if (rc != PK_OK) return rc;
    return decode_blocks(a->scratch, e->stored_size, buf, e->raw_size);
}

/* ============================================================ B: rdx/rdb/fdata */
typedef struct {
    uint16_t index;
    uint8_t mount;
    uint32_t name_hash;
    int state;      /* 0 = not opened, 1 = open, 2 = missing, 3 = bad */
    int bad_rc;
    void *f;
    uint64_t size;
} rdx_slot;

struct pk_assets {
    pk_io io;          /* copy of the caller's io */
    pk_io *owned_io;   /* stdio io created by pk_assets_open, freed on close */
    char *base;        /* asset folder relative to the io root, no trailing '/' ("" = root) */
    rdx_slot *rdx;
    size_t rdx_count;
    pk_asset_record *rec;
    size_t count;
    uint8_t *scratch;
    size_t scratch_cap;
};

/* B1 */
static int parse_rdx(pk_assets *s, const uint8_t *d, size_t n) {
    if (n % 8) return PK_EFORMAT;
    s->rdx_count = n / 8;
    s->rdx = (rdx_slot *)calloc(s->rdx_count ? s->rdx_count : 1, sizeof *s->rdx);
    if (!s->rdx) return PK_ENOMEM;
    for (size_t i = 0; i < s->rdx_count; i++) {
        s->rdx[i].index = rd16(d + 8 * i);
        s->rdx[i].mount = d[8 * i + 2];
        s->rdx[i].name_hash = rd32(d + 8 * i + 4);
    }
    return PK_OK;
}

/* B2 */
#define RDB_MIN_RECORD (0x38 + 13)
static int parse_rdb(pk_assets *s, const uint8_t *d, size_t n) {
    if (n < 0x14 || memcmp(d, "_DRK0000", 8) != 0) return PK_EFORMAT;
    uint32_t hsz = rd32(d + 8);
    uint32_t count = rd32(d + 0x10);
    if (hsz < 0x14 || hsz > n) return PK_EFORMAT;
    if (count > (n - hsz) / RDB_MIN_RECORD) return PK_EFORMAT;
    s->rec = (pk_asset_record *)calloc(count ? count : 1, sizeof *s->rec);
    if (!s->rec) return PK_ENOMEM;
    uint64_t pos = hsz;
    for (uint32_t i = 0; i < count; i++) {
        if (pos > n || n - pos < 0x10) return PK_EFORMAT;
        const uint8_t *r = d + pos;
        if (memcmp(r, "IDRK0000", 8) != 0) return PK_EFORMAT;
        uint32_t len = rd32(r + 0x08);
        if (len < RDB_MIN_RECORD || len > n - pos) return PK_EFORMAT;
        if (rd32(r + 0x10) != 13) return PK_EFORMAT;               /* tail (locator) length */
        pk_asset_record *o = &s->rec[i];
        o->raw_size = rd32(r + 0x18);
        o->asset_id = rd32(r + 0x24);
        o->type_hash = rd32(r + 0x28);
        const uint8_t *t = r + len - 13;                              /* locator */
        o->loc_kind = t[0];
        o->loc_flags = t[1];
        o->loc_offset = rd32(t + 2);
        o->loc_size = rd32(t + 6);
        o->rdx_index = rd16(t + 10);
        o->rdb_offset = pos;
        uint64_t end = pos + len;
        pos = pos + align_up(len, 4);                                 /* next record */
        if (i + 1 == count && end != n && pos != n) return PK_EFORMAT; /* walk ends at EOF */
    }
    if (count == 0 && pos != n) return PK_EFORMAT;
    s->count = count;
    return PK_OK;
}

int pk_assets_open_io(pk_assets **out, const pk_io *io, const char *asset_dir_rel) {
    if (!out || !io_valid(io) || !asset_dir_rel) return PK_EARG;
    *out = NULL;
    pk_assets *s = (pk_assets *)calloc(1, sizeof *s);
    if (!s) return PK_ENOMEM;
    s->io = *io;
    size_t rl = strlen(asset_dir_rel);
    while (rl > 0 && (asset_dir_rel[rl - 1] == '/' || asset_dir_rel[rl - 1] == '\\')) rl--;
    s->base = (char *)malloc(rl + 1);
    if (!s->base) {
        free(s);
        return PK_ENOMEM;
    }
    memcpy(s->base, asset_dir_rel, rl);
    s->base[rl] = 0;

    int rc;
    uint8_t *d = NULL;
    size_t n = 0;
    char *p = path_join(s->base, "root.rdx");
    if (!p) rc = PK_ENOMEM;
    else rc = read_file(&s->io, p, (uint64_t)8 << 16, &d, &n);
    free(p);
    if (rc == PK_OK) rc = parse_rdx(s, d, n);
    free(d);
    d = NULL;
    if (rc == PK_OK) {
        p = path_join(s->base, "root.rdb");
        if (!p) rc = PK_ENOMEM;
        else rc = read_file(&s->io, p, PK_MAX_ALLOC, &d, &n);
        free(p);
        if (rc == PK_OK) rc = parse_rdb(s, d, n);
        free(d);
    }
    if (rc != PK_OK) {
        if (rc == PK_MISSING) rc = PK_EIO;
        pk_assets_close(s);
        return rc;
    }
    *out = s;
    return PK_OK;
}

int pk_assets_open(pk_assets **out, const char *root_dir) {
    if (!out || !root_dir) return PK_EARG;
    *out = NULL;
    pk_io *io = pk_io_stdio(root_dir);
    if (!io) return PK_ENOMEM;
    int rc = pk_assets_open_io(out, io, "");
    if (rc != PK_OK) {
        pk_io_stdio_free(io);
        return rc;
    }
    (*out)->owned_io = io;
    return PK_OK;
}

void pk_assets_close(pk_assets *s) {
    if (!s) return;
    for (size_t i = 0; i < s->rdx_count; i++)
        if (s->rdx[i].f) s->io.close(s->io.ctx, s->rdx[i].f);
    free(s->rdx);
    free(s->rec);
    free(s->scratch);
    free(s->base);
    pk_io_stdio_free(s->owned_io);
    free(s);
}

size_t pk_assets_count(const pk_assets *s) { return s ? s->count : 0; }

int pk_assets_record(const pk_assets *s, size_t i, pk_asset_record *r) {
    if (!s || !r || i >= s->count) return PK_EARG;
    *r = s->rec[i];
    return PK_OK;
}

/* B1 path rule + B3 file header. */
static int open_fdata(pk_assets *s, rdx_slot *x) {
    if (x->state == 1) return PK_OK;
    if (x->state == 2) return PK_MISSING;
    if (x->state == 3) return x->bad_rc;
    char name[64];
    if (x->mount == 255)
        snprintf(name, sizeof name, "0x%08x.fdata", (unsigned)x->name_hash);
    else
        snprintf(name, sizeof name, "MountPoint_%u/0x%08x.fdata", (unsigned)x->mount,
                 (unsigned)x->name_hash);
    char *p = path_join(s->base, name);
    if (!p) return PK_ENOMEM;
    x->size = 0;
    x->f = s->io.open(s->io.ctx, p, &x->size);
    free(p);
    if (!x->f) {
        /* pk_io.open has no error channel: an absent/unopenable file = not installed. */
        x->state = 2;
        return PK_MISSING;
    }
    uint8_t h[16];
    int rc = PK_OK;
    if (x->size < 16) rc = PK_EFORMAT;
    else rc = io_read_at(&s->io, x->f, x->size, 0, h, 16);
    if (rc == PK_OK && (memcmp(h, "PDRK0000", 8) != 0 || rd32(h + 8) != 0x10)) rc = PK_EFORMAT;
    if (rc != PK_OK) {
        s->io.close(s->io.ctx, x->f);
        x->f = NULL;
        x->state = 3;
        x->bad_rc = rc;
        return rc;
    }
    x->state = 1;
    return PK_OK;
}

/* B3: chunk list { u16 n; u64 checksum; n bytes zlib } until n == 0. */
static int decode_chunks(const uint8_t *p, uint64_t n, uint8_t *out, uint64_t raw) {
    uint64_t pos = 0, o = 0;
    for (;;) {
        if (n - pos < 2) return PK_EFORMAT;
        uint16_t zn = rd16(p + pos);
        pos += 2;
        if (zn == 0) break;
        if (n - pos < 8 || n - pos - 8 < zn) return PK_EFORMAT;
        pos += 8; /* B4 checksum: skipped (seed table not available) */
        uint64_t want = raw - o;
        if (want == 0) return PK_EFORMAT;
        if (want > 16384) want = 16384;
        int rc = inflate_zlib(p + pos, zn, out + o, (size_t)want);
        if (rc != PK_OK) return rc;
        o += want;
        pos += zn;
    }
    if (o != raw) return PK_EFORMAT;
    if (pos != n) return PK_EFORMAT; /* the u16 0 ends the payload */
    return PK_OK;
}

int pk_assets_read(pk_assets *s, size_t i, uint8_t *buf, size_t cap, size_t *out_len) {
    if (!s || !out_len || i >= s->count || (!buf && cap)) return PK_EARG;
    *out_len = 0;
    const pk_asset_record *r = &s->rec[i];
    if (r->loc_kind != 1 || r->loc_flags != 0x04) return PK_UNSUPPORTED; /* B2 */
    rdx_slot *x = NULL;
    for (size_t k = 0; k < s->rdx_count; k++)
        if (s->rdx[k].index == r->rdx_index) {
            x = &s->rdx[k];
            break;
        }
    if (!x) return PK_EFORMAT;
    int rc = open_fdata(s, x);
    if (rc != PK_OK) return rc;
    uint64_t off = r->loc_offset, len = r->loc_size;
    if (len < 0x20 || off > x->size || len > x->size - off) return PK_EFORMAT;
    rc = grow(&s->scratch, &s->scratch_cap, len);
    if (rc != PK_OK) return rc;
    rc = io_read_at(&s->io, x->f, x->size, off, s->scratch, (size_t)len);
    if (rc != PK_OK) return rc;
    const uint8_t *h = s->scratch;
    /* B3 record header */
    if (memcmp(h, "IDRK0000", 8) != 0) return PK_EFORMAT;
    if (rd64(h + 0x08) != len) return PK_EFORMAT;
    uint64_t psz = rd64(h + 0x10), rsz = rd64(h + 0x18);
    if (rsz != r->raw_size) return PK_EFORMAT;
    if (psz > len - 0x20) return PK_EFORMAT;
    if (rsz > PK_MAX_ALLOC) return PK_EFORMAT;
    *out_len = (size_t)rsz;
    if (cap < rsz) return PK_EBUFFER;
    const uint8_t *pl = h + (len - psz);
    if (psz == rsz) {
        if (rsz) memcpy(buf, pl, (size_t)rsz);
        return PK_OK;
    }
    return decode_chunks(pl, psz, buf, rsz);
}
