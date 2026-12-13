#include "gfx_soft.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <vector>

namespace gfx {
namespace soft {

namespace {

struct Tex {
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // 0xAARRGGBB
    bool used = false;
    bool opaque = false;  // alle Pixel deckend (Poster, Videobild): kopieren statt mischen
    uint32_t gen = 0;     // ändert sich bei jedem Hochladen (für den Skalier-Cache)
};

uint32_t *g_fb = nullptr;
int g_w = 0, g_h = 0;
int g_cx0 = 0, g_cy0 = 0, g_cx1 = 0, g_cy1 = 0;  // Ausschnitt [x0,x1) x [y0,y1)
std::vector<Tex> g_tex;                          // id = Index + 1
std::vector<unsigned> g_free;
int g_calls = 0;
bool g_clear_pending = false;  // Löschen erst beim ersten Zeichnen (entfällt bei gradient())
uint32_t g_clear_color = 0xFF000000u;

inline int alpha256(float a) {
    int v = (int)(a * 256.0f + 0.5f);
    return v < 0 ? 0 : v > 256 ? 256 : v;
}

inline uint32_t pack(const Color &c) {
    auto ch = [](float v) { return (uint32_t)std::clamp((int)(v * 255.0f + 0.5f), 0, 255); };
    return 0xFF000000u | (ch(c.r) << 16) | (ch(c.g) << 8) | ch(c.b);
}

// d = s * a + d * (1 - a), a in 0..256. Rot und Blau in einem Schritt.
inline uint32_t blend(uint32_t d, uint32_t s, uint32_t a) {
    const uint32_t ia = 256 - a;
    uint32_t rb = (((s & 0xFF00FF) * a + (d & 0xFF00FF) * ia) >> 8) & 0xFF00FF;
    uint32_t g = (((s & 0x00FF00) * a + (d & 0x00FF00) * ia) >> 8) & 0x00FF00;
    return 0xFF000000u | rb | g;
}

// --- SSE2: 4 Pixel je Schritt, 16-Bit-Kanäle --------------------------------------
// Rechnung (s * a + d * (256 - a)) >> 8 bleibt unter 65536, passt also in u16.

// n Pixel mit fester Farbe c und fester Deckkraft a (0..256) mischen.
void blend_const(uint32_t *p, int n, uint32_t c, uint32_t a) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i sa = _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_set1_epi32((int)c), zero), _mm_set1_epi16((short)a));
    const __m128i ia = _mm_set1_epi16((short)(256 - a));
    const __m128i opaque = _mm_set1_epi32((int)0xFF000000u);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i d = _mm_loadu_si128((const __m128i *)(p + i));
        __m128i lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(d, zero), ia), sa), 8);
        __m128i hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(d, zero), ia), sa), 8);
        _mm_storeu_si128((__m128i *)(p + i), _mm_or_si128(_mm_packus_epi16(lo, hi), opaque));
    }
    for (; i < n; i++) p[i] = blend(p[i], c, a);
}

// 4 Pixel s über d mit je eigener Deckkraft a[0..3] (0..256).
inline __m128i blend4(__m128i d, __m128i s, const uint16_t *a) {
    const __m128i zero = _mm_setzero_si128(), k256 = _mm_set1_epi16(256);
    const __m128i alo = _mm_set_epi16((short)a[1], (short)a[1], (short)a[1], (short)a[1], (short)a[0], (short)a[0],
                                      (short)a[0], (short)a[0]);
    const __m128i ahi = _mm_set_epi16((short)a[3], (short)a[3], (short)a[3], (short)a[3], (short)a[2], (short)a[2],
                                      (short)a[2], (short)a[2]);
    __m128i lo = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(s, zero), alo),
                               _mm_mullo_epi16(_mm_unpacklo_epi8(d, zero), _mm_sub_epi16(k256, alo)));
    __m128i hi = _mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(s, zero), ahi),
                               _mm_mullo_epi16(_mm_unpackhi_epi8(d, zero), _mm_sub_epi16(k256, ahi)));
    return _mm_or_si128(_mm_packus_epi16(_mm_srli_epi16(lo, 8), _mm_srli_epi16(hi, 8)),
                        _mm_set1_epi32((int)0xFF000000u));
}

// n Pixel src über dst mit Deckkraft je Pixel alpha[i].
void blend_var(uint32_t *dst, const uint32_t *src, const uint16_t *alpha, int n) {
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const uint16_t *a = alpha + i;
        if ((a[0] | a[1] | a[2] | a[3]) == 0) continue;
        if (a[0] == 256 && a[1] == 256 && a[2] == 256 && a[3] == 256) {
            _mm_storeu_si128((__m128i *)(dst + i),
                             _mm_or_si128(_mm_loadu_si128((const __m128i *)(src + i)), _mm_set1_epi32((int)0xFF000000u)));
            continue;
        }
        _mm_storeu_si128((__m128i *)(dst + i),
                         blend4(_mm_loadu_si128((const __m128i *)(dst + i)), _mm_loadu_si128((const __m128i *)(src + i)), a));
    }
    for (; i < n; i++)
        if (alpha[i]) dst[i] = alpha[i] >= 256 ? (src[i] | 0xFF000000u) : blend(dst[i], src[i], alpha[i]);
}

// n Pixel src über dst mit fester Deckkraft a (src deckend, z. B. Hintergrundbild).
void blend_src_const(uint32_t *dst, const uint32_t *src, int n, uint32_t a) {
    const __m128i zero = _mm_setzero_si128(), av = _mm_set1_epi16((short)a), ia = _mm_set1_epi16((short)(256 - a));
    const __m128i opaque = _mm_set1_epi32((int)0xFF000000u);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i d = _mm_loadu_si128((const __m128i *)(dst + i)), sv = _mm_loadu_si128((const __m128i *)(src + i));
        __m128i lo = _mm_srli_epi16(
            _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(sv, zero), av), _mm_mullo_epi16(_mm_unpacklo_epi8(d, zero), ia)), 8);
        __m128i hi = _mm_srli_epi16(
            _mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(sv, zero), av), _mm_mullo_epi16(_mm_unpackhi_epi8(d, zero), ia)), 8);
        _mm_storeu_si128((__m128i *)(dst + i), _mm_or_si128(_mm_packus_epi16(lo, hi), opaque));
    }
    for (; i < n; i++) dst[i] = blend(dst[i], src[i], a);
}

// n Pixel mit fester Farbe c und Deckkraft je Pixel alpha[i] mischen.
void blend_color_var(uint32_t *dst, uint32_t c, const uint16_t *alpha, int n) {
    const __m128i src = _mm_set1_epi32((int)c);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const uint16_t *a = alpha + i;
        if ((a[0] | a[1] | a[2] | a[3]) == 0) continue;
        _mm_storeu_si128((__m128i *)(dst + i), blend4(_mm_loadu_si128((const __m128i *)(dst + i)), src, a));
    }
    for (; i < n; i++)
        if (alpha[i]) dst[i] = alpha[i] >= 256 ? c : blend(dst[i], c, alpha[i]);
}

// Deckkraft je Pixel aus dem Alphakanal (mal globale Deckkraft ga)
inline void alpha_from(const uint32_t *px, uint16_t *out, int n, int ga) {
    if (ga >= 256)
        for (int i = 0; i < n; i++) {
            const uint32_t sa = px[i] >> 24;
            out[i] = (uint16_t)(sa == 255 ? 256 : sa);
        }
    else
        for (int i = 0; i < n; i++) out[i] = (uint16_t)(((px[i] >> 24) * (uint32_t)ga) >> 8);
}

// Zwischenspeicher je Zeile (Hauptthread, also ohne Sperren)
std::vector<uint32_t> g_row_px;
std::vector<uint16_t> g_row_a;
std::vector<int> g_row_x;
std::vector<float> g_row_s, g_row_t;

// Vorskalierte große Bilder (Hintergrundbild): bleibt gültig, solange Textur,
// Zielgröße und Ausschnitt gleich sind.
struct Scaled {
    unsigned id = 0;
    uint32_t gen = 0;
    int w = 0, h = 0;
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    int uses = 0;
    std::vector<uint32_t> px;
    uint64_t last = 0;
};
Scaled g_scaled[64];  // reicht für alle sichtbaren Poster plus Hintergrund
uint64_t g_scaled_clock = 0;

void span(int y, int x0, int x1, uint32_t c, int a) {
    if (y < g_cy0 || y >= g_cy1) return;
    x0 = std::max(x0, g_cx0);
    x1 = std::min(x1, g_cx1);
    if (x0 >= x1 || a <= 0) return;
    uint32_t *p = g_fb + (size_t)y * g_w;
    if (a >= 256) std::fill(p + x0, p + x1, c);
    else blend_const(p + x0, x1 - x0, c, (uint32_t)a);
}

inline void pixel(int x, int y, uint32_t c, int a) {
    if (x < g_cx0 || x >= g_cx1 || y < g_cy0 || y >= g_cy1 || a <= 0) return;
    uint32_t &d = g_fb[(size_t)y * g_w + x];
    d = a >= 256 ? c : blend(d, c, (uint32_t)a);
}

const Tex *tex(unsigned id) {
    if (id == 0 || id > g_tex.size() || !g_tex[id - 1].used) return nullptr;
    return &g_tex[id - 1];
}

void convert(Tex &t, int w, int h, const uint8_t *rgba) {
    t.gen++;
    t.w = w;
    t.h = h;
    t.px.resize((size_t)w * h);
    if (!rgba) {
        std::fill(t.px.begin(), t.px.end(), 0u);
        return;
    }
    const size_t n = (size_t)w * h;
    uint32_t all = 0xFF;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *s = rgba + i * 4;
        all &= s[3];
        t.px[i] = ((uint32_t)s[3] << 24) | ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
    }
    t.opaque = all == 0xFF;
}

// Abdeckung eines Pixels (Mitte px,py) durch einen Kreis um (cx,cy) mit Radius r.
inline float disc(float px, float py, float cx, float cy, float r) {
    float d = std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy));
    return std::clamp(r - d + 0.5f, 0.0f, 1.0f);
}

// Projektive Abbildung Einheitsquadrat -> Viereck (Heckbert) und ihre Umkehrung:
// für einen Bildschirmpunkt (x, y) ist (s, t) = (S/W, T/W) mit S, T, W linear in x, y.
struct Homography {
    double m[9];  // Bildschirm -> (S, T, W)
    bool ok = false;
    bool affine = false;  // W konstant: keine Division je Pixel
};

Homography homography(const Point p[4]) {
    Homography H;
    const double x0 = p[0].x, y0 = p[0].y, x1 = p[1].x, y1 = p[1].y, x2 = p[2].x, y2 = p[2].y, x3 = p[3].x,
                 y3 = p[3].y;
    const double dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    const double dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    double g = 0, h = 0;
    const double det = dx1 * dy2 - dx2 * dy1;
    if (std::fabs(dx3) > 1e-6 || std::fabs(dy3) > 1e-6) {
        if (std::fabs(det) < 1e-12) return H;
        g = (dx3 * dy2 - dx2 * dy3) / det;
        h = (dx1 * dy3 - dx3 * dy1) / det;
    }
    const double a = x1 - x0 + g * x1, b = x3 - x0 + h * x3, c = x0;
    const double d = y1 - y0 + g * y1, e = y3 - y0 + h * y3, f = y0;
    // Inverse von [[a b c][d e f][g h 1]] (Adjunkte; Skalierung egal)
    double A[9] = {e - f * h, c * h - b, b * f - c * e, f * g - d, a - c * g, c * d - a * f,
                   d * h - e * g, b * g - a * h, a * e - b * d};
    // W im Viereck positiv machen, damit 0 <= S <= W als lineare Bedingung taugt
    const double cx = (x0 + x1 + x2 + x3) / 4, cy = (y0 + y1 + y2 + y3) / 4;
    const double wc = A[6] * cx + A[7] * cy + A[8];
    if (std::fabs(wc) < 1e-12) return H;
    if (wc < 0)
        for (double &v : A) v = -v;
    memcpy(H.m, A, sizeof A);
    H.ok = true;
    H.affine = std::fabs(A[6]) < 1e-12 && std::fabs(A[7]) < 1e-12;
    return H;
}

// x-Bereich [lo, hi] der Pixelmitten (x + 0.5) mit f(x) = A + B * (x + 0.5) >= 0
inline void restrict(double A, double B, double &lo, double &hi) {
    if (std::fabs(B) < 1e-12) {
        if (A < 0) hi = lo - 1;  // leer
        return;
    }
    const double x = -A / B - 0.5;
    if (B > 0) lo = std::max(lo, x);
    else hi = std::min(hi, x);
}

// Für jede Zeile im Viereck row(y, x0, n, s[], t[]) aufrufen: n Pixel ab x0
// mit ihren Koordinaten im Einheitsquadrat. Den Innenbereich jeder Zeile
// liefern direkt die linearen Bedingungen 0 <= S, T <= W.
template <typename Fn>
void each_row_in_quad(const Point p[4], Fn row) {
    Homography H = homography(p);
    if (!H.ok) return;
    float miny = p[0].y, maxy = p[0].y;
    for (int i = 1; i < 4; i++) {
        miny = std::min(miny, p[i].y);
        maxy = std::max(maxy, p[i].y);
    }
    const double *m = H.m;
    const int y0 = std::max(g_cy0, (int)std::floor(miny)), y1 = std::min(g_cy1, (int)std::ceil(maxy));
    g_row_s.resize((size_t)g_w);
    g_row_t.resize((size_t)g_w);
    float *rs = g_row_s.data(), *rt = g_row_t.data();
    for (int y = y0; y < y1; y++) {
        const double py = y + 0.5;
        const double S0 = m[1] * py + m[2], T0 = m[4] * py + m[5], W0 = m[7] * py + m[8];
        double lo = g_cx0, hi = g_cx1 - 1;
        restrict(S0, m[0], lo, hi);              // S >= 0
        restrict(W0 - S0, m[6] - m[0], lo, hi);  // S <= W
        restrict(T0, m[3], lo, hi);              // T >= 0
        restrict(W0 - T0, m[6] - m[3], lo, hi);  // T <= W
        const int xa = (int)std::ceil(lo), xb = (int)std::floor(hi);
        if (xa > xb) continue;
        const int n = xb - xa + 1;
        float S = (float)(S0 + m[0] * (xa + 0.5)), T = (float)(T0 + m[3] * (xa + 0.5));
        const float dS = (float)m[0], dT = (float)m[3];
        if (H.affine) {
            const float iw = (float)(1.0 / W0);
            for (int i = 0; i < n; i++, S += dS, T += dT) {
                rs[i] = std::clamp(S * iw, 0.0f, 1.0f);
                rt[i] = std::clamp(T * iw, 0.0f, 1.0f);
            }
        } else {
            float W = (float)(W0 + m[6] * (xa + 0.5));
            const float dW = (float)m[6];
            for (int i = 0; i < n; i++, S += dS, T += dT, W += dW) {
                const float iw = 1.0f / W;
                rs[i] = std::clamp(S * iw, 0.0f, 1.0f);
                rt[i] = std::clamp(T * iw, 0.0f, 1.0f);
            }
        }
        row(y, xa, n, rs, rt);
    }
}

}  // namespace

bool init(uint32_t *framebuffer, int w, int h) {
    g_fb = framebuffer;
    g_w = w;
    g_h = h;
    set_clip(false, 0, 0, 0, 0);
    return g_fb != nullptr;
}

void begin(const Color &clear) {
    g_clear_color = pack(clear);
    g_clear_pending = true;
    set_clip(false, 0, 0, 0, 0);
    g_calls = 0;
}

void ensure_clear() {
    if (!g_clear_pending) return;
    g_clear_pending = false;
    std::fill(g_fb, g_fb + (size_t)g_w * g_h, g_clear_color);
}

void gradient(const Color &top, const Color &bottom) {
    g_clear_pending = false;  // jedes Pixel wird ohnehin geschrieben
    g_calls++;
    for (int y = 0; y < g_h; y++) {
        const uint32_t c = pack(mix(top, bottom, (y + 0.5f) / g_h));
        std::fill(g_fb + (size_t)y * g_w, g_fb + (size_t)(y + 1) * g_w, c);
    }
}

int draw_calls() { return g_calls; }

Texture texture_create(int w, int h, const uint8_t *rgba) {
    unsigned id;
    if (!g_free.empty()) {
        id = g_free.back();
        g_free.pop_back();
    } else {
        g_tex.emplace_back();
        id = (unsigned)g_tex.size();
    }
    Tex &t = g_tex[id - 1];
    t.used = true;
    convert(t, w, h, rgba);
    Texture out;
    out.id = id;
    out.w = w;
    out.h = h;
    return out;
}

void texture_update(Texture &t, int w, int h, const uint8_t *rgba) {
    if (!tex(t.id)) {
        t = texture_create(w, h, rgba);
        return;
    }
    convert(g_tex[t.id - 1], w, h, rgba);
    t.w = w;
    t.h = h;
}

void texture_free(Texture &t) {
    if (tex(t.id)) {
        Tex &x = g_tex[t.id - 1];
        x.used = false;
        x.px.clear();
        x.px.shrink_to_fit();
        x.gen++;
        g_free.push_back(t.id);
        for (Scaled &sc : g_scaled)
            if (sc.id == t.id) sc = Scaled{};
    }
    t = Texture{};
}

void set_clip(bool on, int x, int y, int w, int h) {
    if (!on) {
        g_cx0 = g_cy0 = 0;
        g_cx1 = g_w;
        g_cy1 = g_h;
        return;
    }
    g_cx0 = std::clamp(x, 0, g_w);
    g_cy0 = std::clamp(y, 0, g_h);
    g_cx1 = std::clamp(x + w, 0, g_w);
    g_cy1 = std::clamp(y + h, 0, g_h);
}

void rect(float x, float y, float w, float h, const Color &c) {
    ensure_clear();
    if (w <= 0 || h <= 0 || c.a <= 0.002f) return;
    g_calls++;
    const uint32_t col = pack(c);
    const int a = alpha256(c.a);
    const int x0 = (int)std::lround(x), x1 = (int)std::lround(x + w);
    const int y0 = (int)std::lround(y), y1 = (int)std::lround(y + h);
    for (int yy = std::max(y0, g_cy0); yy < std::min(y1, g_cy1); yy++) span(yy, x0, x1, col, a);
}

void rounded_rect(float x, float y, float w, float h, float r, const Color &c) {
    ensure_clear();
    r = std::min(r, std::min(w, h) / 2.0f);
    if (r <= 0.5f) {
        soft::rect(x, y, w, h, c);
        return;
    }
    if (w <= 0 || h <= 0 || c.a <= 0.002f) return;
    g_calls++;
    const uint32_t col = pack(c);
    const int a = alpha256(c.a);
    const int x0 = (int)std::lround(x), x1 = (int)std::lround(x + w);
    const int y0 = (int)std::lround(y), y1 = (int)std::lround(y + h);
    const float fx0 = (float)x0, fy0 = (float)y0, fx1 = (float)x1, fy1 = (float)y1;
    const int ri = (int)std::ceil(r);
    for (int yy = std::max(y0, g_cy0); yy < std::min(y1, g_cy1); yy++) {
        const float py = yy + 0.5f;
        const bool top = py < fy0 + r, bottom = py > fy1 - r;
        if (!top && !bottom) {
            span(yy, x0, x1, col, a);
            continue;
        }
        const float cy = top ? fy0 + r : fy1 - r;
        // Ecken pixelweise mit Kantenglättung, Mitte am Stück
        for (int xx = x0; xx < std::min(x0 + ri, x1); xx++)
            pixel(xx, yy, col, (int)(a * disc(xx + 0.5f, py, fx0 + r, cy, r)));
        for (int xx = std::max(x1 - ri, x0 + ri); xx < x1; xx++)
            pixel(xx, yy, col, (int)(a * disc(xx + 0.5f, py, fx1 - r, cy, r)));
        span(yy, x0 + ri, x1 - ri, col, a);
    }
}

void outline(float x, float y, float w, float h, float r, float t, const Color &c) {
    ensure_clear();
    if (w <= 0 || h <= 0 || c.a <= 0.002f) return;
    r = std::min(r, std::min(w, h) / 2.0f);
    // gerade Kanten
    soft::rect(x + r, y, w - 2 * r, t, c);
    soft::rect(x + r, y + h - t, w - 2 * r, t, c);
    soft::rect(x, y + r, t, h - 2 * r, c);
    soft::rect(x + w - t, y + r, t, h - 2 * r, c);
    if (r <= 0.5f) return;
    // Ecken als Ring: äußerer Kreis minus innerer
    const uint32_t col = pack(c);
    const int a = alpha256(c.a);
    const float cx[4] = {x + r, x + w - r, x + w - r, x + r};
    const float cy[4] = {y + r, y + r, y + h - r, y + h - r};
    const float bx[4] = {x, x + w - r, x + w - r, x};
    const float by[4] = {y, y, y + h - r, y + h - r};
    const float ri = std::max(0.0f, r - t);
    for (int k = 0; k < 4; k++) {
        const int xs = (int)std::floor(bx[k]), xe = (int)std::ceil(bx[k] + r);
        const int ys = (int)std::floor(by[k]), ye = (int)std::ceil(by[k] + r);
        for (int yy = ys; yy < ye; yy++)
            for (int xx = xs; xx < xe; xx++) {
                const float px = xx + 0.5f, py = yy + 0.5f;
                float cov = disc(px, py, cx[k], cy[k], r) - disc(px, py, cx[k], cy[k], ri);
                if (cov > 0.004f) pixel(xx, yy, col, (int)(a * cov));
            }
    }
}

// Großes skaliertes Bild aus dem Cache (oder nullptr, wenn es sich nicht lohnt).
const uint32_t *scaled_cache(unsigned id, const Tex *t, int w, int h, float u0, float v0, float u1, float v1) {
    if ((int64_t)w * h < 16000) return nullptr;
    g_scaled_clock++;
    Scaled *hit = nullptr, *victim = &g_scaled[0];
    for (Scaled &sc : g_scaled) {
        if (sc.id == id && sc.gen == t->gen && sc.w == w && sc.h == h && sc.u0 == u0 && sc.v0 == v0 && sc.u1 == u1 &&
            sc.v1 == v1)
            hit = &sc;
        if (sc.last < victim->last) victim = &sc;
    }
    if (!hit) {
        // erst beim zweiten Mal anlegen: Videobilder ändern sich jedes Bild
        hit = victim;
        *hit = Scaled{};
        hit->id = id;
        hit->gen = t->gen;
        hit->w = w;
        hit->h = h;
        hit->u0 = u0;
        hit->v0 = v0;
        hit->u1 = u1;
        hit->v1 = v1;
    }
    hit->last = g_scaled_clock;
    if (++hit->uses < 2) return nullptr;
    if (hit->px.empty()) {
        hit->px.resize((size_t)w * h);
        const double du = (u1 - u0) * t->w / (double)w, dv = (v1 - v0) * t->h / (double)h;
        std::vector<int> xs((size_t)w);
        for (int i = 0; i < w; i++) xs[(size_t)i] = std::clamp((int)(u0 * t->w + du * (i + 0.5)), 0, t->w - 1);
        for (int yy = 0; yy < h; yy++) {
            const int ty = std::clamp((int)(v0 * t->h + dv * (yy + 0.5)), 0, t->h - 1);
            const uint32_t *src = t->px.data() + (size_t)ty * t->w;
            uint32_t *dst = hit->px.data() + (size_t)yy * w;
            for (int i = 0; i < w; i++) dst[i] = src[xs[(size_t)i]];
        }
    }
    return hit->px.data();
}

void image(unsigned id, float x, float y, float w, float h, float alpha, float u0, float v0, float u1, float v1) {
    ensure_clear();
    const Tex *t = tex(id);
    if (!t || w <= 0 || h <= 0 || alpha <= 0.002f || t->w == 0) return;
    g_calls++;
    const int ga = alpha256(alpha);
    const int x0 = (int)std::lround(x), x1 = (int)std::lround(x + w);
    const int y0 = (int)std::lround(y), y1 = (int)std::lround(y + h);
    if (x1 <= x0 || y1 <= y0) return;
    const int cx0 = std::max(x0, g_cx0), cx1 = std::min(x1, g_cx1);
    const int cy0 = std::max(y0, g_cy0), cy1 = std::min(y1, g_cy1);
    if (cx0 >= cx1 || cy0 >= cy1) return;
    const int n = cx1 - cx0;
    g_row_a.resize((size_t)n);
    uint16_t *ra = g_row_a.data();

    // 1) Originalgröße (Schrift, Symbole): Quellzeilen direkt verwenden
    const int sx0 = (int)std::lround(u0 * t->w), sy0 = (int)std::lround(v0 * t->h);
    const bool unscaled = std::lround((u1 - u0) * t->w) == x1 - x0 && std::lround((v1 - v0) * t->h) == y1 - y0;
    // 2) Großes skaliertes Bild aus dem Cache: ebenfalls zeilenweise direkt
    const uint32_t *cache = unscaled ? nullptr : scaled_cache(id, t, x1 - x0, y1 - y0, u0, v0, u1, v1);
    if (unscaled || cache) {
        for (int yy = cy0; yy < cy1; yy++) {
            const uint32_t *src;
            if (cache) src = cache + (size_t)(yy - y0) * (x1 - x0) + (cx0 - x0);
            else {
                const int ty = std::clamp(sy0 + (yy - y0), 0, t->h - 1);
                src = t->px.data() + (size_t)ty * t->w + std::clamp(sx0 + (cx0 - x0), 0, t->w - 1);
            }
            uint32_t *dst = g_fb + (size_t)yy * g_w + cx0;
            if (t->opaque) {
                if (ga >= 256) memcpy(dst, src, (size_t)n * 4);
                else blend_src_const(dst, src, n, (uint32_t)ga);
            } else {
                alpha_from(src, ra, n, ga);
                blend_var(dst, src, ra, n);
            }
        }
        return;
    }

    // 3) Allgemein: nächster Texel über eine Spaltentabelle
    const double du = (u1 - u0) * t->w / (double)(x1 - x0), dv = (v1 - v0) * t->h / (double)(y1 - y0);
    g_row_x.resize((size_t)n);
    for (int i = 0; i < n; i++)
        g_row_x[(size_t)i] = std::clamp((int)(u0 * t->w + du * (cx0 + i - x0 + 0.5)), 0, t->w - 1);
    g_row_px.resize((size_t)n);
    uint32_t *rp = g_row_px.data();
    for (int yy = cy0; yy < cy1; yy++) {
        const int ty = std::clamp((int)(v0 * t->h + dv * (yy - y0 + 0.5)), 0, t->h - 1);
        const uint32_t *src = t->px.data() + (size_t)ty * t->w;
        uint32_t *dst = g_fb + (size_t)yy * g_w + cx0;
        const int *xi = g_row_x.data();
        if (t->opaque && ga >= 256) {
            for (int i = 0; i < n; i++) dst[i] = src[xi[i]];
            continue;
        }
        for (int i = 0; i < n; i++) rp[i] = src[xi[i]];
        if (t->opaque) blend_src_const(dst, rp, n, (uint32_t)ga);
        else {
            alpha_from(rp, ra, n, ga);
            blend_var(dst, rp, ra, n);
        }
    }
}

void image_quad(unsigned id, const Point p[4], float alpha, float v0, float v1) {
    ensure_clear();
    const Tex *t = tex(id);
    if (!t || alpha <= 0.002f || t->w == 0) return;
    g_calls++;
    const int ga = alpha256(alpha);
    const int tw = t->w, th = t->h;
    const uint32_t *px = t->px.data();
    g_row_px.resize((size_t)g_w);
    g_row_a.resize((size_t)g_w);
    each_row_in_quad(p, [&](int y, int x0, int n, const float *s, const float *tt) {
        uint32_t *rp = g_row_px.data();
        for (int i = 0; i < n; i++) {
            const int tx = std::min(tw - 1, (int)(s[i] * tw));
            const int ty = std::clamp((int)((v0 + tt[i] * (v1 - v0)) * th), 0, th - 1);
            rp[i] = px[(size_t)ty * tw + tx];
        }
        uint32_t *dst = g_fb + (size_t)y * g_w + x0;
        if (t->opaque) {
            if (ga >= 256) memcpy(dst, rp, (size_t)n * 4);
            else blend_src_const(dst, rp, n, (uint32_t)ga);
        } else {
            alpha_from(rp, g_row_a.data(), n, ga);
            blend_var(dst, rp, g_row_a.data(), n);
        }
    });
}

// Konvexes Viereck (auch entartet zum Dreieck) zeilenweise füllen.
void solid_quad(const Point p[4], const Color &c) {
    ensure_clear();
    if (c.a <= 0.002f) return;
    g_calls++;
    const uint32_t col = pack(c);
    const uint32_t a = (uint32_t)alpha256(c.a);
    float miny = p[0].y, maxy = p[0].y;
    for (int i = 1; i < 4; i++) {
        miny = std::min(miny, p[i].y);
        maxy = std::max(maxy, p[i].y);
    }
    const int y0 = std::max(g_cy0, (int)std::floor(miny)), y1 = std::min(g_cy1, (int)std::ceil(maxy));
    for (int y = y0; y < y1; y++) {
        const float py = y + 0.5f;
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < 4; i++) {
            const Point &e0 = p[i], &e1 = p[(i + 1) & 3];
            if ((py < e0.y) == (py < e1.y)) continue;  // Kante schneidet die Zeile nicht
            const float x = e0.x + (py - e0.y) * (e1.x - e0.x) / (e1.y - e0.y);
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
        if (lo > hi) continue;
        int xa = std::max(g_cx0, (int)std::lround(lo)), xb = std::min(g_cx1, (int)std::lround(hi));
        if (xa >= xb) continue;
        uint32_t *dst = g_fb + (size_t)y * g_w + xa;
        if (a >= 256) std::fill(dst, dst + (xb - xa), col);
        else blend_const(dst, xb - xa, col, a);
    }
}

void fade_quad(const Point p[4], const Color &c, float a0, float a1) {
    ensure_clear();
    if (c.a <= 0.002f) return;
    g_calls++;
    const uint32_t col = pack(c);
    a0 = std::clamp(a0, 0.0f, 1.0f) * c.a;
    a1 = std::clamp(a1, 0.0f, 1.0f) * c.a;
    const float k0 = a0 * 256.0f + 0.5f, dk = (a1 - a0) * 256.0f;
    g_row_a.resize((size_t)g_w);
    each_row_in_quad(p, [&](int y, int x0, int n, const float *, const float *t) {
        uint16_t *ra = g_row_a.data();
        for (int i = 0; i < n; i++) ra[i] = (uint16_t)std::clamp((int)(k0 + dk * t[i]), 0, 256);
        blend_color_var(g_fb + (size_t)y * g_w + x0, col, ra, n);
    });
}

void fade_rect(float x, float y, float w, float h, const Color &c, float a0, float a1, bool vertical) {
    ensure_clear();
    if (w <= 0 || h <= 0 || c.a <= 0.002f) return;
    g_calls++;
    const uint32_t col = pack(c);
    a0 = std::clamp(a0, 0.0f, 1.0f) * c.a;
    a1 = std::clamp(a1, 0.0f, 1.0f) * c.a;
    const int x0 = (int)std::lround(x), x1 = (int)std::lround(x + w);
    const int y0 = (int)std::lround(y), y1 = (int)std::lround(y + h);
    if (vertical) {
        for (int yy = std::max(y0, g_cy0); yy < std::min(y1, g_cy1); yy++) {
            float k = (yy + 0.5f - y0) / (float)(y1 - y0);
            span(yy, x0, x1, col, alpha256(a0 + (a1 - a0) * k));
        }
    } else {
        const int cx0 = std::max(x0, g_cx0), cx1 = std::min(x1, g_cx1);
        if (cx0 >= cx1) return;
        std::vector<uint16_t> row((size_t)(cx1 - cx0));
        for (int xx = cx0; xx < cx1; xx++) {
            float k = (xx + 0.5f - x0) / (float)(x1 - x0);
            row[(size_t)(xx - cx0)] = (uint16_t)alpha256(a0 + (a1 - a0) * k);
        }
        for (int yy = std::max(y0, g_cy0); yy < std::min(y1, g_cy1); yy++)
            blend_color_var(g_fb + (size_t)yy * g_w + cx0, col, row.data(), cx1 - cx0);
    }
}

}  // namespace soft
}  // namespace gfx
