/* DEFLATE decoder from Modtopia (MIT). */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
/* ---------------------------------------------------------------- DEFLATE */
typedef struct {
    const uint8_t *in;
    size_t inn, pos;
    uint32_t bits;
    int nbits;
    uint8_t *out;
    size_t outn, o;
    int bad;
} Inf;
static int getbits(Inf *s, int n) {   /* LSB first */
    while (s->nbits < n) {
        if (s->pos >= s->inn) { s->bad = 1; return 0; }
        s->bits |= (uint32_t)s->in[s->pos++] << s->nbits;
        s->nbits += 8;
    }
    int v = (int)(s->bits & ((1u << n) - 1));
    s->bits >>= n;
    s->nbits -= n;
    return v;
}
/* A canonical Huffman code: how many codes of each length, and the symbols in code order */
typedef struct { short count[16]; short sym[320]; } Huff;
static int huff_build(Huff *h, const uint8_t *len, int n) {
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;   /* no codes (a distance code may be empty) */
    int left = 1;
    for (int l = 1; l < 16; l++) {
        left = (left << 1) - h->count[l];
        if (left < 0) return -1;   /* over-subscribed */
    }
    short offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (short)(offs[l] + h->count[l]);
    for (int i = 0; i < n; i++)
        if (len[i]) h->sym[offs[len[i]]++] = (short)i;
    return 0;
}
static int decode(Inf *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= getbits(s, 1);
        if (s->bad) return -1;
        int c = h->count[l];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c;
        first = (first + c) << 1;
        code <<= 1;
    }
    s->bad = 1;
    return -1;
}
static const short LBASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const short LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const short DBASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const short DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static int codes(Inf *s, const Huff *lit, const Huff *dist) {
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (s->o >= s->outn) return -1;
            s->out[s->o++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            size_t len = (size_t)(LBASE[sym] + getbits(s, LEXT[sym]));
            int d = decode(s, dist);
            if (d < 0 || d >= 30) return -1;
            size_t dist_ = (size_t)(DBASE[d] + getbits(s, DEXT[d]));
            if (s->bad || dist_ > s->o || s->o + len > s->outn) return -1;
            for (size_t i = 0; i < len; i++, s->o++) s->out[s->o] = s->out[s->o - dist_];
        }
    }
}
int atlas_inflate(const uint8_t *in, size_t inn, uint8_t *out, size_t outn) {
    Inf s = {in, inn, 0, 0, 0, out, outn, 0, 0};
    Huff lit, dist;
    int last;
    do {
        last = getbits(&s, 1);
        int type = getbits(&s, 2);
        if (s.bad) return -1;
        if (type == 0) {   /* stored */
            s.bits = 0, s.nbits = 0;
            if (s.pos + 4 > s.inn) return -1;
            unsigned len = in[s.pos] | in[s.pos + 1] << 8, nlen = in[s.pos + 2] | in[s.pos + 3] << 8;
            s.pos += 4;
            if ((len ^ 0xffff) != nlen || s.pos + len > s.inn || s.o + len > s.outn) return -1;
            memcpy(out + s.o, in + s.pos, len);
            s.pos += len, s.o += len;
        } else if (type == 1) {   /* fixed codes */
            uint8_t l[288];
            for (int i = 0; i < 144; i++) l[i] = 8;
            for (int i = 144; i < 256; i++) l[i] = 9;
            for (int i = 256; i < 280; i++) l[i] = 7;
            for (int i = 280; i < 288; i++) l[i] = 8;
            huff_build(&lit, l, 288);
            for (int i = 0; i < 30; i++) l[i] = 5;
            huff_build(&dist, l, 30);
            if (codes(&s, &lit, &dist)) return -1;
        } else if (type == 2) {   /* dynamic codes */
            int nlen = getbits(&s, 5) + 257, ndist = getbits(&s, 5) + 1, ncode = getbits(&s, 4) + 4;
            if (s.bad || nlen > 286 || ndist > 30) return -1;
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t l[320] = {0};
            for (int i = 0; i < ncode; i++) l[order[i]] = (uint8_t)getbits(&s, 3);
            Huff lc;
            if (s.bad || huff_build(&lc, l, 19)) return -1;
            memset(l, 0, sizeof l);
            for (int i = 0; i < nlen + ndist;) {
                int sym = decode(&s, &lc);
                if (sym < 0) return -1;
                if (sym < 16) { l[i++] = (uint8_t)sym; continue; }
                int rep, val = 0;
                if (sym == 16) {
                    if (!i) return -1;
                    val = l[i - 1];
                    rep = 3 + getbits(&s, 2);
                } else if (sym == 17) {
                    rep = 3 + getbits(&s, 3);
                } else {
                    rep = 11 + getbits(&s, 7);
                }
                if (s.bad || i + rep > nlen + ndist) return -1;
                while (rep--) l[i++] = (uint8_t)val;
            }
            if (!l[256] || huff_build(&lit, l, nlen) || huff_build(&dist, l + nlen, ndist)) return -1;
            if (codes(&s, &lit, &dist)) return -1;
        } else {
            return -1;
        }
    } while (!last);
    return s.o == outn ? 0 : -1;
}

