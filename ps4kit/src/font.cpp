#include "font.h"

#include "pk.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../third_party/stb_truetype.h"
#pragma clang diagnostic pop

#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>

namespace font {

namespace {

constexpr int ATLAS = 1024;

struct Glyph {
    bool ok = false;
    int x0 = 0, y0 = 0, w = 0, h = 0;  // im Atlas
    float ox = 0, oy = 0;              // Versatz zum Stift (oy relativ zur Grundlinie)
    float advance = 0;
};

struct Atlas {
    std::vector<uint8_t> cov = std::vector<uint8_t>(ATLAS * ATLAS, 0);
    int pen_x = 1, pen_y = 1, row_h = 0;
    unsigned version = 1;
    struct ColorTex {
        gfx::Texture tex;
        unsigned version = 0;
    };
    std::map<uint32_t, ColorTex> colored;
    std::vector<uint8_t> scratch;
};

Atlas g_atlas;
int g_next_font_id = 1;

}  // namespace

struct Font {
    int id;
    std::string data;
    stbtt_fontinfo info;
    std::unordered_map<uint64_t, Glyph> glyphs;  // (size << 32) | codepoint
};

namespace {

void atlas_reset() {
    std::fill(g_atlas.cov.begin(), g_atlas.cov.end(), 0);
    g_atlas.pen_x = g_atlas.pen_y = 1;
    g_atlas.row_h = 0;
    g_atlas.version++;
}

std::vector<Font *> g_fonts;

const Glyph &glyph(Font *f, int size, uint32_t cp) {
    uint64_t key = ((uint64_t)size << 32) | cp;
    auto it = f->glyphs.find(key);
    if (it != f->glyphs.end()) return it->second;

    Glyph g;
    float scale = stbtt_ScaleForPixelHeight(&f->info, (float)size);
    int gi = stbtt_FindGlyphIndex(&f->info, (int)cp);
    if (gi == 0 && cp != ' ') gi = stbtt_FindGlyphIndex(&f->info, '?');
    int adv, lsb;
    stbtt_GetGlyphHMetrics(&f->info, gi, &adv, &lsb);
    g.advance = adv * scale;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(&f->info, gi, scale, scale, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w > 0 && h > 0 && w < ATLAS / 4 && h < ATLAS / 4) {
        if (g_atlas.pen_x + w + 1 >= ATLAS) {
            g_atlas.pen_x = 1;
            g_atlas.pen_y += g_atlas.row_h + 1;
            g_atlas.row_h = 0;
        }
        if (g_atlas.pen_y + h + 1 >= ATLAS) {
            // Atlas voll: alles verwerfen, Glyphen werden neu gerastert.
            pk::log("font: Atlas voll, neu aufbauen");
            for (Font *o : g_fonts) o->glyphs.clear();
            atlas_reset();
            return glyph(f, size, cp);
        }
        stbtt_MakeGlyphBitmap(&f->info, &g_atlas.cov[g_atlas.pen_y * ATLAS + g_atlas.pen_x], w, h, ATLAS, scale,
                              scale, gi);
        g.x0 = g_atlas.pen_x;
        g.y0 = g_atlas.pen_y;
        g.w = w;
        g.h = h;
        g.ox = (float)x0;
        g.oy = (float)y0;
        g.ok = true;
        g_atlas.pen_x += w + 1;
        if (h > g_atlas.row_h) g_atlas.row_h = h;
        g_atlas.version++;
    }
    return f->glyphs[key] = g;
}

unsigned color_texture(const gfx::Color &c) {
    uint32_t key = ((uint32_t)(c.r * 255) << 16) | ((uint32_t)(c.g * 255) << 8) | (uint32_t)(c.b * 255);
    Atlas::ColorTex &ct = g_atlas.colored[key];
    if (ct.version != g_atlas.version) {
        // Nur bis zur aktuellen Zeile hochladen.
        int rows = std::min(ATLAS, g_atlas.pen_y + g_atlas.row_h + 1);
        g_atlas.scratch.resize((size_t)ATLAS * ATLAS * 4);
        uint8_t *d = g_atlas.scratch.data();
        const uint8_t r = (uint8_t)(c.r * 255), gg = (uint8_t)(c.g * 255), b = (uint8_t)(c.b * 255);
        for (int i = 0; i < ATLAS * rows; i++) {
            d[i * 4] = r;
            d[i * 4 + 1] = gg;
            d[i * 4 + 2] = b;
            d[i * 4 + 3] = g_atlas.cov[i];
        }
        if (!ct.tex.valid()) {
            std::memset(d + (size_t)ATLAS * rows * 4, 0, (size_t)ATLAS * (ATLAS - rows) * 4);
            ct.tex = gfx::texture_create(ATLAS, ATLAS, d);
        } else {
            gfx::texture_update(ct.tex, ATLAS, ATLAS, d);
        }
        ct.version = g_atlas.version;
    }
    return ct.tex.id;
}

float ascent_px(Font *f, float px) {
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    float scale = stbtt_ScaleForPixelHeight(&f->info, px);
    return asc * scale;
}

}  // namespace

uint32_t next_codepoint(const char *&p, const char *end) {
    const unsigned char *s = (const unsigned char *)p;
    uint32_t c = *s++;
    if (c >= 0xF0 && s + 2 < (const unsigned char *)end + 0) {
        c = ((c & 0x07) << 18) | ((s[0] & 0x3F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        s += 3;
    } else if (c >= 0xE0 && s + 1 < (const unsigned char *)end) {
        c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F);
        s += 2;
    } else if (c >= 0xC0 && s < (const unsigned char *)end) {
        c = ((c & 0x1F) << 6) | (s[0] & 0x3F);
        s += 1;
    }
    p = (const char *)s;
    return c;
}

Font *load(const std::vector<std::string> &candidates) {
    for (const std::string &path : candidates) {
        auto f = std::make_unique<Font>();
        if (!pk::read_file(path, f->data) || f->data.empty()) continue;
        const unsigned char *d = (const unsigned char *)f->data.data();
        if (!stbtt_InitFont(&f->info, d, stbtt_GetFontOffsetForIndex(d, 0))) {
            pk::log("font: %s nicht lesbar", path.c_str());
            continue;
        }
        f->id = g_next_font_id++;
        pk::log("font: %s", path.c_str());
        g_fonts.push_back(f.get());
        return f.release();
    }
    pk::log("font: keine Schrift gefunden");
    return nullptr;
}

float line_height(Font *f, float px) {
    (void)f;
    return std::round(px * 1.2f);
}

float width(Font *f, float px, const std::string &s) {
    if (!f) return 0;
    int size = (int)std::lround(px);
    float w = 0;
    const char *p = s.data(), *e = p + s.size();
    while (p < e) w += glyph(f, size, next_codepoint(p, e)).advance;
    return w;
}

float draw(Font *f, float px, const std::string &s, float x, float y, const gfx::Color &c, Align a) {
    if (!f || s.empty()) return 0;
    int size = (int)std::lround(px);
    float w = width(f, px, s);
    if (a == CENTER) x -= w / 2;
    else if (a == RIGHT) x -= w;
    // Erst alle Glyphen rastern (kann den Atlas ändern), dann zeichnen.
    float base = std::round(y + (line_height(f, px) - px) / 2 + ascent_px(f, px));
    unsigned tex = color_texture(c);
    float pen = std::round(x);
    const char *p = s.data(), *e = p + s.size();
    const float inv = 1.0f / ATLAS;
    while (p < e) {
        const Glyph &g = glyph(f, size, next_codepoint(p, e));
        if (g.ok) {
            float gx = std::round(pen + g.ox), gy = base + g.oy;
            gfx::textured_rect(tex, gx, gy, (float)g.w, (float)g.h, g.x0 * inv, g.y0 * inv, (g.x0 + g.w) * inv,
                               (g.y0 + g.h) * inv, c.a);
        }
        pen += g.advance;
    }
    return w;
}

std::string ellipsize(Font *f, float px, const std::string &s, float max_w) {
    if (width(f, px, s) <= max_w) return s;
    const std::string dots = "\xE2\x80\xA6";
    float budget = max_w - width(f, px, dots);
    int size = (int)std::lround(px);
    float w = 0;
    const char *p = s.data(), *e = p + s.size();
    const char *cut = p;
    while (p < e) {
        const char *before = p;
        w += glyph(f, size, next_codepoint(p, e)).advance;
        if (w > budget) break;
        cut = p;
        (void)before;
    }
    std::string out(s.data(), cut);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out + dots;
}

std::vector<std::string> wrap(Font *f, float px, const std::string &s, float max_w, int max_lines) {
    std::vector<std::string> lines;
    std::string line, word;
    auto push_word = [&]() {
        if (word.empty()) return;
        std::string cand = line.empty() ? word : line + " " + word;
        if (!line.empty() && width(f, px, cand) > max_w) {
            lines.push_back(line);
            line = word;
        } else {
            line = cand;
        }
        word.clear();
    };
    for (char ch : s) {
        if (ch == ' ' || ch == '\t') push_word();
        else if (ch == '\n') {
            push_word();
            lines.push_back(line);
            line.clear();
        } else word += ch;
    }
    push_word();
    if (!line.empty()) lines.push_back(line);
    if (max_lines > 0 && (int)lines.size() > max_lines) {
        lines.resize(max_lines);
        lines.back() = ellipsize(f, px, lines.back() + " \xE2\x80\xA6", max_w);
    }
    return lines;
}

float draw_wrapped(Font *f, float px, const std::string &s, float x, float y, float max_w, const gfx::Color &c,
                   int max_lines, float line_gap) {
    auto lines = wrap(f, px, s, max_w, max_lines);
    float lh = std::round(px * line_gap);
    for (size_t i = 0; i < lines.size(); i++) draw(f, px, lines[i], x, y + i * lh, c);
    return lines.size() * lh;
}

}  // namespace font
