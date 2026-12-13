// YUV 4:2:0 -> RGBA auf der CPU (Piglet hat keinen YUV-Shader).
// SSE2, 16 Pixel je Schritt, 6 Bit Festkomma mit sättigender 16-Bit-Rechnung.
// Quellen: 8 Bit planar (yuv420p) und 10 Bit planar (yuv420p10le, auf 8 Bit
// gekürzt). BT.709 für HD, BT.601 für SD; begrenzter oder voller Bereich.
#pragma once

#include <cstddef>
#include <cstdint>
#include <emmintrin.h>

namespace yuv {

struct Coef {
    int16_t yoff, ky, rv, gu, gv, bu;  // * 64
};

inline Coef coef(bool bt709, bool full_range) {
    // Werte * 64 (gerundet)
    if (bt709) return full_range ? Coef{0, 64, 101, 12, 30, 119} : Coef{16, 75, 115, 14, 34, 135};
    return full_range ? Coef{0, 64, 90, 22, 46, 113} : Coef{16, 75, 102, 25, 52, 129};
}

inline uint8_t clamp(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// Eine Zeile. Y: w Werte, U/V: (w+1)/2 Werte. T = uint8_t oder uint16_t (10 Bit).
template <typename T>
inline void row(const T *y, const T *u, const T *v, uint8_t *out, int w, const Coef &c) {
    const int shift = sizeof(T) == 2 ? 2 : 0;
    int x = 0;
    const __m128i yoff = _mm_set1_epi16(c.yoff), k128 = _mm_set1_epi16(128);
    const __m128i ky = _mm_set1_epi16(c.ky), rv = _mm_set1_epi16(c.rv), gu = _mm_set1_epi16(c.gu),
                  gv = _mm_set1_epi16(c.gv), bu = _mm_set1_epi16(c.bu);
    const __m128i zero = _mm_setzero_si128(), alpha = _mm_set1_epi8((char)0xFF);
    for (; x + 16 <= w; x += 16) {
        __m128i y0, y1, u8, v8;  // y0/y1: je 8 Werte als int16; u8/v8: 8 Werte als int16
        if (sizeof(T) == 1) {
            __m128i yy = _mm_loadu_si128((const __m128i *)(y + x));
            y0 = _mm_unpacklo_epi8(yy, zero);
            y1 = _mm_unpackhi_epi8(yy, zero);
            u8 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(u + x / 2)), zero);
            v8 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(v + x / 2)), zero);
        } else {
            y0 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(y + x)), shift);
            y1 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(y + x + 8)), shift);
            u8 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(u + x / 2)), shift);
            v8 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(v + x / 2)), shift);
        }
        u8 = _mm_sub_epi16(u8, k128);
        v8 = _mm_sub_epi16(v8, k128);
        // Farbanteile für 16 Pixel (jeder Wert doppelt)
        __m128i u0 = _mm_unpacklo_epi16(u8, u8), u1 = _mm_unpackhi_epi16(u8, u8);
        __m128i v0 = _mm_unpacklo_epi16(v8, v8), v1 = _mm_unpackhi_epi16(v8, v8);
        __m128i l0 = _mm_mullo_epi16(_mm_sub_epi16(y0, yoff), ky);
        __m128i l1 = _mm_mullo_epi16(_mm_sub_epi16(y1, yoff), ky);
        auto ch = [&](__m128i l, __m128i uu, __m128i vv, __m128i &r, __m128i &g, __m128i &b) {
            r = _mm_srai_epi16(_mm_adds_epi16(l, _mm_mullo_epi16(vv, rv)), 6);
            g = _mm_srai_epi16(_mm_subs_epi16(_mm_subs_epi16(l, _mm_mullo_epi16(uu, gu)), _mm_mullo_epi16(vv, gv)), 6);
            b = _mm_srai_epi16(_mm_adds_epi16(l, _mm_mullo_epi16(uu, bu)), 6);
        };
        __m128i r0, g0, b0, r1, g1, b1;
        ch(l0, u0, v0, r0, g0, b0);
        ch(l1, u1, v1, r1, g1, b1);
        __m128i r = _mm_packus_epi16(r0, r1), g = _mm_packus_epi16(g0, g1), b = _mm_packus_epi16(b0, b1);
        __m128i rg_lo = _mm_unpacklo_epi8(r, g), rg_hi = _mm_unpackhi_epi8(r, g);
        __m128i ba_lo = _mm_unpacklo_epi8(b, alpha), ba_hi = _mm_unpackhi_epi8(b, alpha);
        __m128i *o = (__m128i *)(out + x * 4);
        _mm_storeu_si128(o + 0, _mm_unpacklo_epi16(rg_lo, ba_lo));
        _mm_storeu_si128(o + 1, _mm_unpackhi_epi16(rg_lo, ba_lo));
        _mm_storeu_si128(o + 2, _mm_unpacklo_epi16(rg_hi, ba_hi));
        _mm_storeu_si128(o + 3, _mm_unpackhi_epi16(rg_hi, ba_hi));
    }
    for (; x < w; x++) {  // Rest
        int Y = (y[x] >> shift) - c.yoff, U = (u[x / 2] >> shift) - 128, V = (v[x / 2] >> shift) - 128;
        int l = Y * c.ky;
        out[x * 4 + 0] = clamp((l + V * c.rv) >> 6);
        out[x * 4 + 1] = clamp((l - U * c.gu - V * c.gv) >> 6);
        out[x * 4 + 2] = clamp((l + U * c.bu) >> 6);
        out[x * 4 + 3] = 255;
    }
}

// Eine Zeile aus halbplanarem YUV (UV verschränkt, wie vom Hardware-Dekoder):
// Y: w Werte, UV: (w+1)/2 Paare. T = uint8_t (NV12) oder uint16_t (10 Bit, rechtsbündig).
template <typename T>
inline void row_sp(const T *y, const T *uv, uint8_t *out, int w, const Coef &c) {
    const int shift = sizeof(T) == 2 ? 2 : 0;
    int x = 0;
    const __m128i yoff = _mm_set1_epi16(c.yoff), k128 = _mm_set1_epi16(128);
    const __m128i ky = _mm_set1_epi16(c.ky), rv = _mm_set1_epi16(c.rv), gu = _mm_set1_epi16(c.gu),
                  gv = _mm_set1_epi16(c.gv), bu = _mm_set1_epi16(c.bu);
    const __m128i zero = _mm_setzero_si128(), alpha = _mm_set1_epi8((char)0xFF);
    const __m128i lo8 = _mm_set1_epi16(0x00FF);
    for (; x + 16 <= w; x += 16) {
        __m128i y0, y1, u8, v8;
        if (sizeof(T) == 1) {
            __m128i yy = _mm_loadu_si128((const __m128i *)(y + x));
            y0 = _mm_unpacklo_epi8(yy, zero);
            y1 = _mm_unpackhi_epi8(yy, zero);
            __m128i c8 = _mm_loadu_si128((const __m128i *)(uv + x));  // 8 Paare U,V
            u8 = _mm_and_si128(c8, lo8);
            v8 = _mm_srli_epi16(c8, 8);
        } else {
            y0 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(y + x)), shift);
            y1 = _mm_srli_epi16(_mm_loadu_si128((const __m128i *)(y + x + 8)), shift);
            // 8 Paare = 16 Werte; als 32-Bit-Wörter: unten U, oben V
            __m128i a = _mm_loadu_si128((const __m128i *)(uv + x)), b = _mm_loadu_si128((const __m128i *)(uv + x + 8));
            __m128i ua = _mm_srai_epi32(_mm_slli_epi32(a, 16), 16), ub = _mm_srai_epi32(_mm_slli_epi32(b, 16), 16);
            u8 = _mm_srli_epi16(_mm_packs_epi32(ua, ub), shift);
            v8 = _mm_srli_epi16(_mm_packs_epi32(_mm_srli_epi32(a, 16), _mm_srli_epi32(b, 16)), shift);
        }
        u8 = _mm_sub_epi16(u8, k128);
        v8 = _mm_sub_epi16(v8, k128);
        __m128i u0 = _mm_unpacklo_epi16(u8, u8), u1 = _mm_unpackhi_epi16(u8, u8);
        __m128i v0 = _mm_unpacklo_epi16(v8, v8), v1 = _mm_unpackhi_epi16(v8, v8);
        __m128i l0 = _mm_mullo_epi16(_mm_sub_epi16(y0, yoff), ky);
        __m128i l1 = _mm_mullo_epi16(_mm_sub_epi16(y1, yoff), ky);
        auto ch = [&](__m128i l, __m128i uu, __m128i vv, __m128i &r, __m128i &g, __m128i &b) {
            r = _mm_srai_epi16(_mm_adds_epi16(l, _mm_mullo_epi16(vv, rv)), 6);
            g = _mm_srai_epi16(_mm_subs_epi16(_mm_subs_epi16(l, _mm_mullo_epi16(uu, gu)), _mm_mullo_epi16(vv, gv)), 6);
            b = _mm_srai_epi16(_mm_adds_epi16(l, _mm_mullo_epi16(uu, bu)), 6);
        };
        __m128i r0, g0, b0, r1, g1, b1;
        ch(l0, u0, v0, r0, g0, b0);
        ch(l1, u1, v1, r1, g1, b1);
        __m128i r = _mm_packus_epi16(r0, r1), g = _mm_packus_epi16(g0, g1), b = _mm_packus_epi16(b0, b1);
        __m128i rg_lo = _mm_unpacklo_epi8(r, g), rg_hi = _mm_unpackhi_epi8(r, g);
        __m128i ba_lo = _mm_unpacklo_epi8(b, alpha), ba_hi = _mm_unpackhi_epi8(b, alpha);
        __m128i *o = (__m128i *)(out + x * 4);
        _mm_storeu_si128(o + 0, _mm_unpacklo_epi16(rg_lo, ba_lo));
        _mm_storeu_si128(o + 1, _mm_unpackhi_epi16(rg_lo, ba_lo));
        _mm_storeu_si128(o + 2, _mm_unpacklo_epi16(rg_hi, ba_hi));
        _mm_storeu_si128(o + 3, _mm_unpackhi_epi16(rg_hi, ba_hi));
    }
    for (; x < w; x++) {  // Rest
        int Y = (y[x] >> shift) - c.yoff, U = (uv[(x / 2) * 2] >> shift) - 128, V = (uv[(x / 2) * 2 + 1] >> shift) - 128;
        int l = Y * c.ky;
        out[x * 4 + 0] = clamp((l + V * c.rv) >> 6);
        out[x * 4 + 1] = clamp((l - U * c.gu - V * c.gv) >> 6);
        out[x * 4 + 2] = clamp((l + U * c.bu) >> 6);
        out[x * 4 + 3] = 255;
    }
}

// Ganzes halbplanares Bild (gemeinsamer Pitch in Bytes für Y und UV).
template <typename T>
inline void convert_sp(const uint8_t *py, const uint8_t *puv, int pitch, uint8_t *out, int out_stride, int w, int h,
                       const Coef &c, int y0 = 0, int y1 = -1) {
    if (y1 < 0) y1 = h;
    for (int yy = y0; yy < y1; yy++)
        row_sp<T>((const T *)(py + (size_t)yy * pitch), (const T *)(puv + (size_t)(yy / 2) * pitch),
                  out + (size_t)yy * out_stride, w, c);
}

// Ganzes Bild. Strides in Bytes.
template <typename T>
inline void convert(const uint8_t *py, const uint8_t *pu, const uint8_t *pv, int sy, int su, int sv, uint8_t *out,
                    int out_stride, int w, int h, const Coef &c, int y0 = 0, int y1 = -1) {
    if (y1 < 0) y1 = h;
    for (int yy = y0; yy < y1; yy++) {
        row<T>((const T *)(py + (size_t)yy * sy), (const T *)(pu + (size_t)(yy / 2) * su),
               (const T *)(pv + (size_t)(yy / 2) * sv), out + (size_t)yy * out_stride, w, c);
    }
}

}  // namespace yuv
