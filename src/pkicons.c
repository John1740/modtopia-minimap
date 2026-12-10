/*
 * MIT License - see pkicons.h for the full notice.
 *
 * _DOK object databases (SPEC2 F1), icon lookup (SPEC2 G2-G5, SPEC3 S2), sprite tables
 * (SPEC3 S1), GT1G texture page decoding (SPEC2 H1-H4, SPEC3 S3) and a minimal stored-deflate
 * PNG writer.
 */
#include "pkicons.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "bcdec.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ====================================================================== F1 */
size_t pk_dok_value_size(uint32_t t) {
    switch (t) {
    case 0: case 1: return 1;
    case 2: return 2;
    case 4: case 5: case 8: return 4;
    case 10: return 16;
    default: return 0; /* 3, 12, 13 and anything else: unknown */
    }
}

#define DOK_HDR_MIN 0x1c
#define IDOK_HDR 0x18

int pk_dok_walk(const uint8_t *p, size_t n, pk_dok_visit visit, void *ctx, pk_dok_info *info) {
    pk_dok_info tmp;
    if (!info) info = &tmp;
    memset(info, 0, sizeof *info);
    if (!p || n < DOK_HDR_MIN || memcmp(p, "_DOK0000", 8) != 0) return PK_EFORMAT;
    uint32_t hs = rd32(p + 0x08);
    uint32_t count = rd32(p + 0x10);
    info->object_count = count;
    info->payload_size_field = rd32(p + 0x18);
    if (hs < DOK_HDR_MIN || hs > n) return PK_EFORMAT;
    if (count > (n - hs) / IDOK_HDR) return PK_EFORMAT;
    size_t pos = hs;
    for (uint32_t i = 0; i < count; i++) {
        if (n - pos < IDOK_HDR) return PK_EFORMAT;
        const uint8_t *o = p + pos;
        if (memcmp(o, "IDOK0000", 8) != 0) return PK_EFORMAT;
        uint32_t len = rd32(o + 0x08);
        if (len < IDOK_HDR || len > n - pos) return PK_EFORMAT;
        uint32_t fc = rd32(o + 0x14);
        if (fc > (len - IDOK_HDR) / 12) return PK_EFORMAT;
        size_t vstart = IDOK_HDR + (size_t)fc * 12;
        size_t avail = len - vstart;
        size_t total = 0;
        int unknown = 0;
        for (uint32_t k = 0; k < fc; k++) {
            const uint8_t *f = o + IDOK_HDR + (size_t)k * 12;
            size_t sz = pk_dok_value_size(rd32(f));
            uint32_t cnt = rd32(f + 4);
            if (sz == 0) {
                unknown = 1;
                break;
            }
            if (cnt > (avail - total) / sz) return PK_EFORMAT;
            total += sz * cnt;
        }
        info->objects++;
        if (unknown) {
            info->skipped_unknown++;
        } else if (visit) {
            pk_dok_object ob;
            ob.object_id = rd32(o + 0x0c);
            ob.type_hash = rd32(o + 0x10);
            ob.field_count = fc;
            ob.field_table = o + IDOK_HDR;
            ob.values = o + vstart;
            ob.values_len = total;
            int r = visit(ctx, &ob);
            if (r) return r;
        }
        /* F1 says back to back (next = start + length); the data pads each object to a 4-byte
         * boundary (the header size 0x1c is 4-aligned too), so the next object starts at
         * start + align(length, 4). The padding of the last object may be absent. */
        size_t next = pos + len;
        size_t padded = (next + 3) & ~(size_t)3;
        pos = padded <= n ? padded : next;
    }
    info->end_offset = pos;
    return PK_OK;
}

int pk_dok_field_at(const pk_dok_object *obj, uint32_t k, pk_dok_field *f) {
    if (!obj || !f || k >= obj->field_count) return PK_EARG;
    size_t off = 0;
    for (uint32_t j = 0;; j++) {
        const uint8_t *e = obj->field_table + (size_t)j * 12;
        size_t sz = pk_dok_value_size(rd32(e));
        uint32_t cnt = rd32(e + 4);
        if (sz == 0) return PK_EFORMAT;
        if (cnt > (obj->values_len - off) / sz) return PK_EFORMAT;
        if (j == k) {
            f->value_type = rd32(e);
            f->value_count = cnt;
            f->name_hash = rd32(e + 8);
            f->values = obj->values + off;
            return PK_OK;
        }
        off += sz * cnt;
    }
}

int pk_dok_find_field(const pk_dok_object *obj, uint32_t name_hash, pk_dok_field *f) {
    if (!obj || !f) return PK_EARG;
    for (uint32_t k = 0; k < obj->field_count; k++)
        if (rd32(obj->field_table + (size_t)k * 12 + 8) == name_hash) return pk_dok_field_at(obj, k, f);
    return PK_NOTFOUND;
}

/* ====================================================================== G */
uint32_t pk_icon_key(const char *name) {
    uint32_t h = 0, p = 1;
    for (const char *c = name; *c; c++) {
        p *= 31u;
        h += p * (uint32_t)(int32_t)(signed char)*c; /* G2: signed byte */
    }
    return h;
}

#define CATALOG_TYPE 0x9d1afa46u
#define CATALOG_KEYS 0xe88c8d60u
#define CATALOG_BINDINGS 0x34cbb458u
/* S2 (replaces SPEC2 G3's 0x3d7e684c): this catalog wins a duplicated key, else the first found. */
#define CATALOG_PREFERRED 0xb4a1803bu
#define BINDING_TYPE 0x79991e79u
#define BINDING_TEXTURE 0xc8bb66dau
#define BINDING_NEXT 0x2856a1b3u
#define BINDING_SPRITE 0x2276fc56u /* S1 */
#define BINDING_MAX_STEPS 8

typedef struct {
    uint32_t key, catalog_id, binding_id;
    uint32_t prio;  /* 0 for the preferred catalog, 1 otherwise */
    uint32_t candidates; /* catalog entries with this key (after de-duplication) */
    uint64_t order; /* discovery order (rdb record order, object order, list order) */
} cat_entry;

typedef struct {
    uint32_t id, texture, next, sprite;
    uint8_t has_texture, has_next, has_sprite;
    uint64_t order;
} bind_entry;

typedef struct {
    uint32_t asset_id;
    uint32_t index;
} asset_entry;

struct pk_icons {
    cat_entry *cat;
    size_t ncat, capcat;
    bind_entry *bind;
    size_t nbind, capbind;
    asset_entry *asset;
    size_t nasset;
    uint64_t order;
    pk_icons_stats *st;
};

static int grow_arr(void **p, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap) return PK_OK;
    size_t nc = *cap ? *cap : 1024;
    while (nc < need) {
        if (nc > ((size_t)1 << 40) / elem) return PK_ENOMEM;
        nc *= 2;
    }
    void *q = realloc(*p, nc * elem);
    if (!q) return PK_ENOMEM;
    *p = q;
    *cap = nc;
    return PK_OK;
}

/* A u32 list field: value types 4 and 5 (F1: "Types 4 and 5 are u32 values"). */
static int u32_field(const pk_dok_object *ob, uint32_t name, pk_dok_field *f) {
    int rc = pk_dok_find_field(ob, name, f);
    if (rc != PK_OK) return rc;
    if (f->value_type != 4 && f->value_type != 5) return PK_EFORMAT;
    return PK_OK;
}

static int visit_obj(void *ctx, const pk_dok_object *ob) {
    pk_icons *ix = (pk_icons *)ctx;
    ix->order++;
    if (ob->type_hash == CATALOG_TYPE) {
        ix->st->catalogs++;
        pk_dok_field kf, bf;
        if (u32_field(ob, CATALOG_KEYS, &kf) != PK_OK || u32_field(ob, CATALOG_BINDINGS, &bf) != PK_OK ||
            kf.value_count != bf.value_count) {
            ix->st->catalog_bad++;
            return 0;
        }
        if (grow_arr((void **)&ix->cat, &ix->capcat, ix->ncat + kf.value_count, sizeof *ix->cat))
            return PK_ENOMEM;
        for (uint32_t i = 0; i < kf.value_count; i++) {
            cat_entry *e = &ix->cat[ix->ncat++];
            e->key = rd32(kf.values + 4 * (size_t)i);
            e->binding_id = rd32(bf.values + 4 * (size_t)i);
            e->catalog_id = ob->object_id;
            e->prio = ob->object_id == CATALOG_PREFERRED ? 0 : 1;
            e->order = (ix->order << 20) | i;
        }
        ix->st->catalog_entries += kf.value_count;
    } else if (ob->type_hash == BINDING_TYPE) {
        if (grow_arr((void **)&ix->bind, &ix->capbind, ix->nbind + 1, sizeof *ix->bind)) return PK_ENOMEM;
        bind_entry *b = &ix->bind[ix->nbind++];
        memset(b, 0, sizeof *b);
        b->id = ob->object_id;
        b->order = ix->order;
        pk_dok_field f;
        if (u32_field(ob, BINDING_TEXTURE, &f) == PK_OK && f.value_count >= 1) {
            b->has_texture = 1;
            b->texture = rd32(f.values);
        }
        if (u32_field(ob, BINDING_NEXT, &f) == PK_OK && f.value_count >= 1) {
            b->has_next = 1;
            b->next = rd32(f.values);
        }
        if (u32_field(ob, BINDING_SPRITE, &f) == PK_OK && f.value_count >= 1) {
            b->has_sprite = 1;
            b->sprite = rd32(f.values);
        }
    }
    return 0;
}

static int cmp_cat(const void *x, const void *y) {
    const cat_entry *a = (const cat_entry *)x, *b = (const cat_entry *)y;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    if (a->prio != b->prio) return a->prio < b->prio ? -1 : 1;
    return a->order < b->order ? -1 : (a->order > b->order);
}

static int cmp_bind(const void *x, const void *y) {
    const bind_entry *a = (const bind_entry *)x, *b = (const bind_entry *)y;
    if (a->id != b->id) return a->id < b->id ? -1 : 1;
    return a->order < b->order ? -1 : (a->order > b->order);
}

static int cmp_asset(const void *x, const void *y) {
    const asset_entry *a = (const asset_entry *)x, *b = (const asset_entry *)y;
    if (a->asset_id != b->asset_id) return a->asset_id < b->asset_id ? -1 : 1;
    return a->index < b->index ? -1 : (a->index > b->index);
}

int pk_icons_build(pk_icons **out, pk_assets *s, pk_icons_stats *stats) {
    if (!out || !s) return PK_EARG;
    *out = NULL;
    pk_icons_stats tmp;
    if (!stats) stats = &tmp;
    memset(stats, 0, sizeof *stats);
    pk_icons *ix = (pk_icons *)calloc(1, sizeof *ix);
    if (!ix) return PK_ENOMEM;
    ix->st = stats;
    size_t n = pk_assets_count(s);
    if (n > UINT32_MAX) {
        free(ix);
        return PK_EFORMAT;
    }
    ix->asset = (asset_entry *)calloc(n ? n : 1, sizeof *ix->asset);
    if (!ix->asset) {
        free(ix);
        return PK_ENOMEM;
    }
    uint8_t *buf = NULL;
    size_t cap = 0;
    int rc = PK_OK;
    for (size_t i = 0; i < n && rc == PK_OK; i++) {
        pk_asset_record r;
        pk_assets_record(s, i, &r);
        ix->asset[i].asset_id = r.asset_id;
        ix->asset[i].index = (uint32_t)i;
        if (r.type_hash != PK_DOK_TYPE_HASH) continue;
        stats->dok_records++;
        size_t len = 0;
        int rr = pk_assets_read(s, i, buf, cap, &len);
        if (rr == PK_EBUFFER) {
            uint8_t *q = (uint8_t *)realloc(buf, len);
            if (!q) {
                rc = PK_ENOMEM;
                break;
            }
            buf = q;
            cap = len;
            rr = pk_assets_read(s, i, buf, cap, &len);
        }
        if (rr == PK_MISSING) {
            stats->dok_missing++;
            continue;
        }
        if (rr != PK_OK) {
            stats->dok_failed++;
            continue;
        }
        pk_dok_info info;
        rr = pk_dok_walk(buf, len, visit_obj, ix, &info);
        if (rr == PK_ENOMEM) {
            rc = rr;
            break;
        }
        if (rr != PK_OK) {
            stats->dok_failed++;
            continue;
        }
        stats->dok_ok++;
        stats->objects += info.objects;
        stats->skipped_unknown += info.skipped_unknown;
        if (info.end_offset != len) stats->dok_end_not_eof++;
        if (info.payload_size_field == len) stats->dok_psize_is_len++;
        uint32_t hs = rd32(buf + 8);
        if (info.payload_size_field == len - hs) stats->dok_psize_is_body++;
    }
    free(buf);
    if (rc != PK_OK) {
        pk_icons_free(ix);
        return rc;
    }
    ix->nasset = n;
    qsort(ix->asset, n, sizeof *ix->asset, cmp_asset);

    /* G3: per key, the preferred catalog wins, otherwise the first entry found. */
    qsort(ix->cat, ix->ncat, sizeof *ix->cat, cmp_cat);
    size_t w = 0;
    for (size_t i = 0; i < ix->ncat; i++) {
        if (w && ix->cat[w - 1].key == ix->cat[i].key) {
            stats->dup_keys++;
            ix->cat[w - 1].candidates++;
            continue;
        }
        ix->cat[w] = ix->cat[i];
        ix->cat[w++].candidates = 1;
    }
    ix->ncat = w;

    /* G4: binding objects by id; the first definition wins. */
    qsort(ix->bind, ix->nbind, sizeof *ix->bind, cmp_bind);
    w = 0;
    for (size_t i = 0; i < ix->nbind; i++) {
        if (w && ix->bind[w - 1].id == ix->bind[i].id) {
            stats->dup_bindings++;
            continue;
        }
        ix->bind[w++] = ix->bind[i];
        if (ix->bind[i].has_sprite && ix->bind[i].sprite) stats->bindings_sprite++;
    }
    ix->nbind = w;
    stats->bindings = (uint32_t)w;
    *out = ix;
    return PK_OK;
}

void pk_icons_free(pk_icons *ix) {
    if (!ix) return;
    free(ix->cat);
    free(ix->bind);
    free(ix->asset);
    free(ix);
}

static const bind_entry *find_bind(const pk_icons *ix, uint32_t id) {
    size_t lo = 0, hi = ix->nbind;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (ix->bind[m].id < id) lo = m + 1;
        else hi = m;
    }
    return lo < ix->nbind && ix->bind[lo].id == id ? &ix->bind[lo] : NULL;
}

int pk_icons_lookup(const pk_icons *ix, uint32_t key, pk_icon_ref *ref) {
    if (!ix || !ref) return PK_EARG;
    memset(ref, 0, sizeof *ref);
    ref->key = key;
    size_t lo = 0, hi = ix->ncat;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (ix->cat[m].key < key) lo = m + 1;
        else hi = m;
    }
    if (lo >= ix->ncat || ix->cat[lo].key != key) return PK_NOTFOUND;
    ref->catalog_id = ix->cat[lo].catalog_id;
    ref->binding_id = ix->cat[lo].binding_id;
    ref->candidates = ix->cat[lo].candidates;
    uint32_t cur = ref->binding_id;
    uint32_t first_sprite = 0, first_sprite_step = 0;
    const bind_entry *tb = NULL; /* binding holding the texture id */
    uint32_t step;
    for (step = 0; step <= BINDING_MAX_STEPS; step++) {
        if (cur == 0) return PK_EFORMAT;
        const bind_entry *b = find_bind(ix, cur);
        if (!b) return PK_MISSING;
        if (b->has_sprite && b->sprite != 0 && first_sprite == 0) {
            first_sprite = b->sprite;
            first_sprite_step = step;
        }
        if (b->has_texture && b->texture != 0) {
            tb = b;
            break;
        }
        if (!b->has_next) return PK_EFORMAT;
        cur = b->next;
    }
    if (!tb) return PK_EFORMAT; /* chain too long or a loop */
    ref->texture_id = tb->texture;
    ref->steps = step;
    /* S1: the texture binding's own sprite table id wins; else the first one in the chain. */
    if (tb->has_sprite && tb->sprite != 0) {
        ref->sprite_table_id = tb->sprite;
        ref->sprite_steps = step;
        return PK_OK;
    }
    if (first_sprite) {
        ref->sprite_table_id = first_sprite;
        ref->sprite_steps = first_sprite_step;
        return PK_OK;
    }
    /* None up to the texture binding: keep following the chain past it (same step limit). */
    const bind_entry *b = tb;
    for (uint32_t s2 = step + 1; s2 <= BINDING_MAX_STEPS && b->has_next && b->next != 0; s2++) {
        b = find_bind(ix, b->next);
        if (!b) break;
        if (b->has_sprite && b->sprite != 0) {
            ref->sprite_table_id = b->sprite;
            ref->sprite_steps = s2;
            break;
        }
    }
    return PK_OK;
}

/* ====================================================================== S1 */
static float rdf32(const uint8_t *p) {
    uint32_t u = rd32(p);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

int pk_sprite_table_count(const uint8_t *p, size_t n, uint32_t *count) {
    if (!p || !count) return PK_EARG;
    *count = 0;
    if (n < 4) return PK_EFORMAT;
    uint32_t c = rd32(p);
    if ((n - 4) % PK_SPRITE_ROW != 0 || (n - 4) / PK_SPRITE_ROW != c) return PK_EFORMAT;
    *count = c;
    return PK_OK;
}

int pk_sprite_table_row(const uint8_t *p, size_t n, uint32_t i, pk_sprite *out) {
    if (!out) return PK_EARG;
    uint32_t c;
    int rc = pk_sprite_table_count(p, n, &c);
    if (rc != PK_OK) return rc;
    if (i >= c) return PK_EARG;
    const uint8_t *r = p + 4 + (size_t)i * PK_SPRITE_ROW;
    memset(out, 0, sizeof *out);
    out->row = i;
    memcpy(out->name, r, PK_SPRITE_NAME_MAX);
    out->name[PK_SPRITE_NAME_MAX] = 0;
    out->page = rd32(r + 64);
    out->u0 = out->v0 = 1.0f;
    out->u1 = out->v1 = 0.0f;
    for (int k = 0; k < 8; k++) {
        float f = rdf32(r + 68 + 4 * k);
        if (!isfinite(f) || f < 0.0f || f > 1.0f) return PK_EFORMAT;
        out->corner[k] = f;
    }
    for (int k = 0; k < 4; k++) {
        float u = out->corner[2 * k], v = out->corner[2 * k + 1];
        if (u < out->u0) out->u0 = u;
        if (v < out->v0) out->v0 = v;
        if (u > out->u1) out->u1 = u;
        if (v > out->v1) out->v1 = v;
    }
    return PK_OK;
}

int pk_sprite_table_find(const uint8_t *p, size_t n, const char *name, pk_sprite *out) {
    if (!name || !out) return PK_EARG;
    uint32_t c;
    int rc = pk_sprite_table_count(p, n, &c);
    if (rc != PK_OK) return rc;
    size_t ln = strlen(name);
    if (ln > PK_SPRITE_NAME_MAX) return PK_NOTFOUND;
    for (uint32_t i = 0; i < c; i++) {
        const uint8_t *r = p + 4 + (size_t)i * PK_SPRITE_ROW;
        if (memcmp(r, name, ln) != 0) continue;
        if (ln < PK_SPRITE_NAME_MAX && r[ln] != 0) continue; /* exact: field must end here */
        return pk_sprite_table_row(p, n, i, out);
    }
    return PK_NOTFOUND;
}

int pk_icons_asset_index(const pk_icons *ix, uint32_t asset_id, size_t *index) {
    if (!ix || !index) return PK_EARG;
    size_t lo = 0, hi = ix->nasset;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (ix->asset[m].asset_id < asset_id) lo = m + 1;
        else hi = m;
    }
    if (lo >= ix->nasset || ix->asset[lo].asset_id != asset_id) return PK_NOTFOUND;
    *index = ix->asset[lo].index;
    return PK_OK;
}

/* ====================================================================== H */
#define GT1G_HDR_MIN 0x1c
#define GT1G_DESC 12 /* +0..+7 fixed bytes, +8 u32 extension size */
/* H1: pixel data of mip 0 starts at descriptor + PIXEL_BASE + extension size. */
#define GT1G_PIXEL_BASE 8

int pk_gt1g_parse_texture(const uint8_t *p, size_t n, uint32_t index, pk_gt1g_info *info) {
    if (!p || !info) return PK_EARG;
    memset(info, 0, sizeof *info);
    if (n < GT1G_HDR_MIN || memcmp(p, "GT1G", 4) != 0) return PK_EFORMAT;
    memcpy(info->version, p + 4, 4);
    info->version[4] = 0;
    info->file_size = rd32(p + 0x08);
    info->header_size = rd32(p + 0x0c);
    info->texture_count = rd32(p + 0x10);
    info->texture_index = index;
    if (info->file_size > n) return PK_EFORMAT;
    size_t fs = info->file_size; /* everything below stays inside the declared file */
    uint32_t hs = info->header_size;
    if (hs < GT1G_HDR_MIN || hs > fs) return PK_EFORMAT;
    uint32_t tc = info->texture_count;
    if (tc == 0 || tc > (fs - hs) / 4) return PK_EFORMAT;
    if (index >= tc) return PK_EARG; /* S3: page must be < texture count */
    uint32_t offi = rd32(p + hs + 4 * (size_t)index);
    if (offi > fs - hs || fs - hs - offi < GT1G_DESC) return PK_EFORMAT;
    size_t d = (size_t)hs + offi;
    /* The descriptor must not overlap the offset table. */
    if (d < (size_t)hs + 4 * (size_t)tc) return PK_EFORMAT;
    const uint8_t *ds = p + d;
    info->descriptor_offset = d;
    info->mip_count = ds[0] >> 4;
    info->format = ds[1];
    uint32_t lw = ds[2] & 15, lh = ds[2] >> 4;
    info->width = 1u << lw;
    info->height = 1u << lh;
    info->ext_size = rd32(ds + 8);
    /* S3: this texture's data runs to the next descriptor in file order, or the end of file. */
    size_t end = fs;
    for (uint32_t j = 0; j < tc; j++) {
        uint32_t oj = rd32(p + hs + 4 * (size_t)j);
        if (oj > fs - hs) continue; /* not a valid descriptor; cannot bound anything */
        size_t dj = (size_t)hs + oj;
        if (dj > d && dj < end) end = dj;
    }
    info->pixel_end = end;
    if (end - d < GT1G_DESC) return PK_EFORMAT;
    if (info->ext_size > end - d - GT1G_PIXEL_BASE) return PK_EFORMAT;
    if (GT1G_PIXEL_BASE + (size_t)info->ext_size < GT1G_DESC) return PK_EFORMAT;
    info->pixel_offset = d + GT1G_PIXEL_BASE + info->ext_size;
    if (info->mip_count == 0) return PK_EFORMAT;
    return PK_OK;
}

int pk_gt1g_parse(const uint8_t *p, size_t n, pk_gt1g_info *info) {
    return pk_gt1g_parse_texture(p, n, 0, info);
}

static size_t pow2_at_least(size_t v) {
    size_t r = 1;
    while (r < v) r <<= 1;
    return r;
}

int pk_gt1g_decode_texture(const uint8_t *p, size_t n, uint32_t index, pk_gt1g_info *info,
                           uint8_t **rgba, size_t *rgba_len) {
    if (!rgba || !rgba_len || !info) return PK_EARG;
    *rgba = NULL;
    *rgba_len = 0;
    int rc = pk_gt1g_parse_texture(p, n, index, info);
    if (rc != PK_OK) return rc;
    int bc7;
    if (info->format == 0x62) bc7 = 0;       /* H2: BC3 */
    else if (info->format == 0x66) bc7 = 1;  /* H2: BC7 */
    else return PK_UNSUPPORTED;
    uint32_t W = info->width, H = info->height;
    size_t bw = (W + 3) / 4, bh = (H + 3) / 4;
    size_t gobs_w = (bw * 16 + 63) / 64;
    size_t BH = pow2_at_least((bh + 7) / 8);
    if (BH > 16) BH = 16;
    const uint8_t *pix = p + info->pixel_offset;
    size_t avail = info->pixel_end - info->pixel_offset; /* S3: this page's range only */
    size_t outn = (size_t)W * H * 4;
    uint8_t *out = (uint8_t *)malloc(outn ? outn : 1);
    if (!out) return PK_ENOMEM;
    for (size_t by = 0; by < bh; by++) {
        for (size_t bx = 0; bx < bw; bx++) {
            /* H3 block-linear address */
            size_t xg = bx % 4, yg = by % 8;
            size_t inner = (yg & 1) | ((yg >> 1 & 1) << 1) | ((xg & 1) << 2) | ((yg >> 2 & 1) << 3) |
                           ((xg >> 1 & 1) << 4);
            size_t gob = (by / (8 * BH)) * gobs_w * BH + (bx / 4) * BH + (by % (8 * BH)) / 8;
            size_t src = (gob * 32 + inner) * 16;
            if (src > avail || avail - src < 16) {
                free(out);
                return PK_EFORMAT;
            }
            /* H4: decode via aligned copies (bcdec reads/writes through int pointers). */
            uint32_t blk[4];
            uint32_t px[16];
            memcpy(blk, pix + src, 16);
            if (bc7) bcdec_bc7(blk, px, 16);
            else bcdec_bc3(blk, px, 16);
            for (size_t y = 0; y < 4; y++) {
                size_t yy = by * 4 + y;
                if (yy >= H) break;
                for (size_t x = 0; x < 4; x++) {
                    size_t xx = bx * 4 + x;
                    if (xx >= W) break;
                    memcpy(out + (yy * W + xx) * 4, (const uint8_t *)px + (y * 4 + x) * 4, 4);
                }
            }
        }
    }
    *rgba = out;
    *rgba_len = outn;
    return PK_OK;
}

int pk_gt1g_decode(const uint8_t *p, size_t n, pk_gt1g_info *info, uint8_t **rgba, size_t *rgba_len) {
    return pk_gt1g_decode_texture(p, n, 0, info, rgba, rgba_len);
}

/* ====================================================================== PNG */
static uint32_t crc_table[256];
static int crc_ready;

static uint32_t crc32_update(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = (v & 1) ? 0xedb88320u ^ (v >> 1) : v >> 1;
            crc_table[i] = v;
        }
        crc_ready = 1;
    }
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int write_chunk(FILE *f, const char *type, const uint8_t *data, size_t n) {
    uint8_t h[8];
    if (n > 0x7fffffffu) return PK_EARG;
    be32(h, (uint32_t)n);
    memcpy(h + 4, type, 4);
    uint32_t c = crc32_update(0xffffffffu, h + 4, 4);
    c = crc32_update(c, data, n) ^ 0xffffffffu;
    uint8_t t[4];
    be32(t, c);
    if (fwrite(h, 1, 8, f) != 8) return PK_EIO;
    if (n && fwrite(data, 1, n, f) != n) return PK_EIO;
    if (fwrite(t, 1, 4, f) != 4) return PK_EIO;
    return PK_OK;
}

int pk_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height) {
    if (!path || !rgba || width == 0 || height == 0 || width > 16384 || height > 16384) return PK_EARG;
    size_t row = (size_t)width * 4 + 1;
    size_t raw = row * height;
    size_t nblk = (raw + 65534) / 65535;
    size_t zn = 2 + raw + nblk * 5 + 4;
    uint8_t *z = (uint8_t *)malloc(zn);
    if (!z) return PK_ENOMEM;
    size_t o = 0;
    z[o++] = 0x78; /* zlib: deflate, 32K window */
    z[o++] = 0x01;
    uint32_t a = 1, b = 0;
    size_t done = 0;
    for (size_t k = 0; k < nblk; k++) {
        size_t len = raw - done < 65535 ? raw - done : 65535;
        z[o++] = (uint8_t)(k + 1 == nblk ? 1 : 0); /* BFINAL, BTYPE 00 (stored) */
        z[o++] = (uint8_t)len;
        z[o++] = (uint8_t)(len >> 8);
        z[o++] = (uint8_t)~len;
        z[o++] = (uint8_t)(~len >> 8);
        for (size_t i = 0; i < len; i++) {
            size_t g = done + i;
            size_t y = g / row, x = g % row;
            uint8_t v = x == 0 ? 0 : rgba[y * (size_t)width * 4 + (x - 1)]; /* filter 0 */
            z[o++] = v;
            a = (a + v) % 65521u;
            b = (b + a) % 65521u;
        }
        done += len;
    }
    be32(z + o, (b << 16) | a);
    o += 4;
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(z);
        return PK_EIO;
    }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    uint8_t ih[13];
    be32(ih, width);
    be32(ih + 4, height);
    ih[8] = 8;  /* bit depth */
    ih[9] = 6;  /* RGBA */
    ih[10] = 0;
    ih[11] = 0;
    ih[12] = 0;
    int rc = fwrite(sig, 1, 8, f) == 8 ? PK_OK : PK_EIO;
    if (rc == PK_OK) rc = write_chunk(f, "IHDR", ih, 13);
    if (rc == PK_OK) rc = write_chunk(f, "IDAT", z, o);
    if (rc == PK_OK) rc = write_chunk(f, "IEND", NULL, 0);
    if (fclose(f) != 0 && rc == PK_OK) rc = PK_EIO;
    free(z);
    return rc;
}
