/* Compensation de mouvement H.264 (8 bits) pour ARM11 : quatre pixels par tour,
 * deux par registre. Résultats identiques au bit près à ceux de FFmpeg.
 * Écrit pour twitch3ds ; même licence que les fichiers FFmpeg qu'il complète (LGPL 2.1+). */
#ifndef H264_FAST_H
#define H264_FAST_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__ARM_FEATURE_SIMD32)
#include <arm_acle.h>
#endif

#define H264F_INLINE static inline __attribute__((always_inline))

H264F_INLINE uint32_t h264f_load(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
H264F_INLINE void h264f_store(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
/* Octets 0 et 2, puis 1 et 3, chacun dans une moitié de mot. */
H264F_INLINE uint32_t h264f_even(uint32_t w) { return w & 0x00ff00ffu; }
H264F_INLINE uint32_t h264f_odd(uint32_t w) { return (w >> 8) & 0x00ff00ffu; }

H264F_INLINE void h264f_out(uint8_t *dst, uint32_t v, int avg)
{
    if (avg) {
        uint32_t d = h264f_load(dst);
        v = (d | v) - (((d ^ v) & 0xfefefefeu) >> 1);  /* moyenne arrondie au-dessus */
    }
    h264f_store(dst, v);
}

/* Deux sommes biaisées de +4096 (toujours positives) vers deux pixels bornés à 0..255. */
H264F_INLINE uint32_t h264f_clip2(uint32_t biased)
{
    uint32_t v = (biased >> 5) & 0x07ff07ffu;
#if defined(__ARM_FEATURE_SIMD32)
    return __usat16(__ssub16(v, 0x00800080u), 8);
#else
    int lo = (int)(v & 0xffff) - 128, hi = (int)(v >> 16) - 128;
    lo = lo < 0 ? 0 : lo > 255 ? 255 : lo;
    hi = hi < 0 ? 0 : hi > 255 ? 255 : hi;
    return (uint32_t)lo | ((uint32_t)hi << 16);
#endif
}

/* Filtre (1, -5, 20, 20, -5, 1) sur deux pixels, +16 et le biais compris. */
H264F_INLINE uint32_t h264f_tap(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)
{
    return (a + f) + (c + d) * 20 + 0x10101010u - (b + e) * 5;
}

/* --- Chrominance, blocs de 8 de large ------------------------------------- */
H264F_INLINE void h264f_chroma8(uint8_t *dst, const uint8_t *src, ptrdiff_t stride,
                                int h, int x, int y, int avg)
{
    const uint32_t A = (8 - x) * (8 - y), B = x * (8 - y), C = (8 - x) * y, D = x * y;
    const uint32_t round = 0x00200020u;
    int i, j;

    if (D) {
        for (j = 0; j < 8; j += 4) {
            const uint8_t *s = src + j;
            uint8_t *o = dst + j;
            uint32_t a = h264f_load(s), b = h264f_load(s + 1);
            uint32_t ae = h264f_even(a), ao = h264f_odd(a), be = h264f_even(b), bo = h264f_odd(b);
            for (i = 0; i < h; i++) {
                uint32_t c, d, ce, co, de, d_o, e, f;
                s += stride;
                c = h264f_load(s);
                d = h264f_load(s + 1);
                ce = h264f_even(c); co = h264f_odd(c);
                de = h264f_even(d); d_o = h264f_odd(d);
                e = ae * A + be * B + ce * C + de * D + round;
                f = ao * A + bo * B + co * C + d_o * D + round;
                h264f_out(o, ((e >> 6) & 0x00ff00ffu) | ((f << 2) & 0xff00ff00u), avg);
                o += stride;
                ae = ce; ao = co; be = de; bo = d_o;
            }
        }
    } else if (B + C) {
        const uint32_t E = B + C;
        const ptrdiff_t step = C ? stride : 1;
        for (i = 0; i < h; i++) {
            for (j = 0; j < 8; j += 4) {
                uint32_t a = h264f_load(src + j), b = h264f_load(src + j + step);
                uint32_t e = h264f_even(a) * A + h264f_even(b) * E + round;
                uint32_t f = h264f_odd(a) * A + h264f_odd(b) * E + round;
                h264f_out(dst + j, ((e >> 6) & 0x00ff00ffu) | ((f << 2) & 0xff00ff00u), avg);
            }
            dst += stride;
            src += stride;
        }
    } else {
        for (i = 0; i < h; i++) {
            h264f_out(dst, h264f_load(src), avg);
            h264f_out(dst + 4, h264f_load(src + 4), avg);
            dst += stride;
            src += stride;
        }
    }
}

/* --- Luminance, filtre horizontal, 8 x 8 ---------------------------------- */
H264F_INLINE void h264f_h8(uint8_t *dst, const uint8_t *src, ptrdiff_t dstStride,
                           ptrdiff_t srcStride, int avg)
{
    int i, j;
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 8; j += 4) {
            const uint8_t *s = src + j;
            uint32_t m = h264f_load(s - 2), z = h264f_load(s), p = h264f_load(s + 2), q = h264f_load(s + 3);
            /* m : -2..1, z : 0..3, p : 2..5, q : 3..6 */
            uint32_t me = h264f_even(m), mo = h264f_odd(m), ze = h264f_even(z), zo = h264f_odd(z);
            uint32_t pe = h264f_even(p), po = h264f_odd(p), qo = h264f_odd(q);
            uint32_t even = h264f_clip2(h264f_tap(me, mo, ze, zo, pe, po));
            uint32_t odd = h264f_clip2(h264f_tap(mo, ze, zo, pe, po, qo));
            h264f_out(dst + j, even | (odd << 8), avg);
        }
        dst += dstStride;
        src += srcStride;
    }
}

/* --- Luminance, filtre vertical, 8 x 8 ------------------------------------ */
H264F_INLINE void h264f_v8(uint8_t *dst, const uint8_t *src, ptrdiff_t dstStride,
                           ptrdiff_t srcStride, int avg)
{
    int i, j;
    for (j = 0; j < 8; j += 4) {
        const uint8_t *s = src + j - 2 * srcStride;
        uint8_t *o = dst + j;
        uint32_t e0, e1, e2, e3, e4, o0, o1, o2, o3, o4, w;
#define H264F_ROW(e, od) w = h264f_load(s); s += srcStride; e = h264f_even(w); od = h264f_odd(w);
        H264F_ROW(e0, o0) H264F_ROW(e1, o1) H264F_ROW(e2, o2) H264F_ROW(e3, o3) H264F_ROW(e4, o4)
        for (i = 0; i < 8; i++) {
            uint32_t e5, o5;
            H264F_ROW(e5, o5)
            h264f_out(o, h264f_clip2(h264f_tap(e0, e1, e2, e3, e4, e5)) |
                         (h264f_clip2(h264f_tap(o0, o1, o2, o3, o4, o5)) << 8), avg);
            o += dstStride;
            e0 = e1; e1 = e2; e2 = e3; e3 = e4; e4 = e5;
            o0 = o1; o1 = o2; o2 = o3; o3 = o4; o4 = o5;
        }
#undef H264F_ROW
    }
}

/* --- Luminance, filtre dans les deux sens, 8 x 8 -------------------------- */
/* Deux pixels (moitiés d'un mot signé) du second passage, vertical. */
H264F_INLINE uint32_t h264f_second(uint32_t r0, uint32_t r1, uint32_t r2,
                                   uint32_t r3, uint32_t r4, uint32_t r5)
{
    /* Les lignes intermédiaires portent un biais de 4096 ; 32 x 4096 au total, retiré ici. */
    int c = (int)((r0 & 0xffff) + (r5 & 0xffff)), b = (int)((r1 & 0xffff) + (r4 & 0xffff));
    int a = (int)((r2 & 0xffff) + (r3 & 0xffff));
    int c1 = (int)((r0 >> 16) + (r5 >> 16)), b1 = (int)((r1 >> 16) + (r4 >> 16));
    int a1 = (int)((r2 >> 16) + (r3 >> 16));
    int lo = (20 * a - 5 * b + c + 512 - 32 * 4096) >> 10;
    int hi = (20 * a1 - 5 * b1 + c1 + 512 - 32 * 4096) >> 10;
#if defined(__ARM_FEATURE_SIMD32)
    return __usat16((uint32_t)(lo & 0xffff) | ((uint32_t)hi << 16), 8);
#else
    lo = lo < 0 ? 0 : lo > 255 ? 255 : lo;
    hi = hi < 0 ? 0 : hi > 255 ? 255 : hi;
    return (uint32_t)lo | ((uint32_t)hi << 16);
#endif
}

H264F_INLINE void h264f_hv8(uint8_t *dst, const uint8_t *src, ptrdiff_t dstStride,
                            ptrdiff_t srcStride, int avg)
{
    /* Premier passage : 13 lignes, somme brute + 4096 (et non + 16). */
    uint32_t tmp[13][4];
    const uint8_t *s = src - 2 * srcStride;
    int i, j;
    for (i = 0; i < 13; i++) {
        for (j = 0; j < 8; j += 4) {
            const uint8_t *p0 = s + j;
            uint32_t m = h264f_load(p0 - 2), z = h264f_load(p0), p = h264f_load(p0 + 2), q = h264f_load(p0 + 3);
            uint32_t me = h264f_even(m), mo = h264f_odd(m), ze = h264f_even(z), zo = h264f_odd(z);
            uint32_t pe = h264f_even(p), po = h264f_odd(p), qo = h264f_odd(q);
            tmp[i][j / 2] = h264f_tap(me, mo, ze, zo, pe, po) - 0x00100010u;
            tmp[i][j / 2 + 1] = h264f_tap(mo, ze, zo, pe, po, qo) - 0x00100010u;
        }
        s += srcStride;
    }
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 4; j += 2) {
            uint32_t even = h264f_second(tmp[i][j], tmp[i + 1][j], tmp[i + 2][j],
                                         tmp[i + 3][j], tmp[i + 4][j], tmp[i + 5][j]);
            uint32_t odd = h264f_second(tmp[i][j + 1], tmp[i + 1][j + 1], tmp[i + 2][j + 1],
                                        tmp[i + 3][j + 1], tmp[i + 4][j + 1], tmp[i + 5][j + 1]);
            h264f_out(dst + j * 2, even | (odd << 8), avg);
        }
        dst += dstStride;
    }
}

/* Points d'entrée appelés par FFmpeg : un corps spécialisé par variante. */
#define H264F_FUNCS(NAME, AVG)                                                             \
static __attribute__((noinline, unused)) void h264f_##NAME##_chroma8(                      \
    uint8_t *d, const uint8_t *s, ptrdiff_t st, int h, int x, int y)                       \
{ h264f_chroma8(d, s, st, h, x, y, AVG); }                                                 \
static __attribute__((noinline, unused)) void h264f_##NAME##_h8(                           \
    uint8_t *d, const uint8_t *s, ptrdiff_t ds, ptrdiff_t ss)                              \
{ h264f_h8(d, s, ds, ss, AVG); }                                                           \
static __attribute__((noinline, unused)) void h264f_##NAME##_v8(                           \
    uint8_t *d, const uint8_t *s, ptrdiff_t ds, ptrdiff_t ss)                              \
{ h264f_v8(d, s, ds, ss, AVG); }                                                           \
static __attribute__((noinline, unused)) void h264f_##NAME##_hv8(                          \
    uint8_t *d, const uint8_t *s, ptrdiff_t ds, ptrdiff_t ss)                              \
{ h264f_hv8(d, s, ds, ss, AVG); }

H264F_FUNCS(put_, 0)
H264F_FUNCS(avg_, 1)

#endif
