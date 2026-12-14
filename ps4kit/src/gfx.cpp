#include "gfx.h"

#include "gfx_soft.h"
#include "gl.h"
#include "pk.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace gfx {

namespace {

enum Kind { SOLID, IMAGE };

struct Program {
    GLuint id = 0;
    GLint m_matrix = -1, vp_matrix = -1, fill = -1, tex = -1, alpha = -1;
};

struct Vertex {
    float x, y, z, w, u, v;
};

struct Clip {
    int x, y, w, h;
};

Program g_prog[2];
std::vector<Vertex> g_batch;
Kind g_kind = SOLID;
GLuint g_tex = 0;
Color g_color;
int g_calls = 0, g_last_calls = 0;
std::vector<Clip> g_clips;
std::vector<float> g_opacity{1.0f};
std::map<uint32_t, Texture> g_ramps_v, g_ramps_h;
bool g_soft = false;  // Software-Zeichenweg (kein Piglet)
int g_upload_mode = 0;

bool load(Program &p, const char *frag) {
    p.id = pk::load_program("swordfish/vpBasic.vert", frag);
    if (!p.id) return false;
    p.m_matrix = glGetUniformLocation(p.id, "uMMatrix");
    p.vp_matrix = glGetUniformLocation(p.id, "uVPMatrix");
    p.fill = glGetUniformLocation(p.id, "fillColor");
    p.tex = glGetUniformLocation(p.id, "texture");
    p.alpha = glGetUniformLocation(p.id, "alpha");
    static const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    glUseProgram(p.id);
    glUniformMatrix4fv(p.m_matrix, 1, GL_FALSE, id);
    glUniformMatrix4fv(p.vp_matrix, 1, GL_FALSE, id);
    if (p.tex >= 0) glUniform1i(p.tex, 0);
    return true;
}

void flush() {
    if (g_batch.empty()) return;
    const Program &p = g_prog[g_kind];
    glUseProgram(p.id);
    if (g_kind == IMAGE) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_tex);
    }
    if (p.fill >= 0) glUniform4f(p.fill, g_color.r, g_color.g, g_color.b, g_color.a);
    if (p.alpha >= 0) glUniform1f(p.alpha, g_color.a);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), &g_batch[0].x);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &g_batch[0].u);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)g_batch.size());
    g_batch.clear();
    g_calls++;
}

void use(Kind k, GLuint tex, const Color &c, size_t verts) {
    bool same = k == g_kind && (k == SOLID || tex == g_tex) && c.r == g_color.r && c.g == g_color.g &&
                c.b == g_color.b && c.a == g_color.a;
    if (!same || g_batch.size() + verts > g_batch.capacity()) {
        flush();
        g_kind = k;
        g_tex = tex;
        g_color = c;
    }
}

inline float opacity() { return g_opacity.back(); }

// Bildschirmpunkt -> Clip-Raum. Mit w > 1 interpoliert GL die
// Texturkoordinaten selbst perspektivisch korrekt.
inline Vertex vtxp(float x, float y, float w, float u, float v) {
    const float nx = x * (2.0f / pk::SCREEN_W) - 1.0f;
    const float ny = 1.0f - y * (2.0f / pk::SCREEN_H);
    return Vertex{nx * w, ny * w, 0, w, u, v};
}

void push_quad(const Vertex &tl, const Vertex &tr, const Vertex &br, const Vertex &bl) {
    g_batch.push_back(tl);
    g_batch.push_back(bl);
    g_batch.push_back(tr);
    g_batch.push_back(tr);
    g_batch.push_back(bl);
    g_batch.push_back(br);
}

void quad(Kind k, GLuint tex, const Color &c, float x, float y, float w, float h, float u0, float v0, float u1,
          float v1) {
    if (w <= 0 || h <= 0 || c.a <= 0.002f) return;
    use(k, tex, c, 6);
    push_quad(vtxp(x, y, 1, u0, v0), vtxp(x + w, y, 1, u1, v0), vtxp(x + w, y + h, 1, u1, v1),
              vtxp(x, y + h, 1, u0, v1));
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, const Color &c) {
    use(SOLID, 0, c, 3);
    g_batch.push_back(vtxp(x0, y0, 1, 0, 0));
    g_batch.push_back(vtxp(x1, y1, 1, 0, 0));
    g_batch.push_back(vtxp(x2, y2, 1, 0, 0));
}

void corner(float cx, float cy, float r, int which, const Color &c) {
    const int seg = std::clamp((int)(r / 2.0f), 4, 16);
    const float start = 3.14159265f * (1.0f + 0.5f * which);
    float ax = cx + r * std::cos(start), ay = cy + r * std::sin(start);
    for (int i = 1; i <= seg; i++) {
        float a = start + 0.5f * 3.14159265f * i / seg;
        float bx = cx + r * std::cos(a), by = cy + r * std::sin(a);
        tri(cx, cy, ax, ay, bx, by, c);
        ax = bx;
        ay = by;
    }
}

const Texture &ramp(std::map<uint32_t, Texture> &cache, const Color &c, bool horizontal) {
    uint32_t key = ((uint32_t)(c.r * 255) << 16) | ((uint32_t)(c.g * 255) << 8) | (uint32_t)(c.b * 255);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    std::vector<uint8_t> px(256 * 4);
    for (int i = 0; i < 256; i++) {
        px[i * 4 + 0] = (uint8_t)(c.r * 255);
        px[i * 4 + 1] = (uint8_t)(c.g * 255);
        px[i * 4 + 2] = (uint8_t)(c.b * 255);
        px[i * 4 + 3] = (uint8_t)i;
    }
    return cache[key] = horizontal ? texture_create(256, 1, px.data()) : texture_create(1, 256, px.data());
}

inline float ramp_coord(float a) { return std::clamp(a, 0.0f, 1.0f) * 255.0f / 256.0f + 0.5f / 256.0f; }

void apply_clip() {
    if (g_soft) {
        if (g_clips.empty()) soft::set_clip(false, 0, 0, 0, 0);
        else soft::set_clip(true, g_clips.back().x, g_clips.back().y, g_clips.back().w, g_clips.back().h);
        return;
    }
    flush();
    if (g_clips.empty()) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    const Clip &c = g_clips.back();
    glEnable(GL_SCISSOR_TEST);
    // GL: Ursprung unten links; auf den echten Bildpuffer umrechnen
    int fw, fh;
    pk::framebuffer_size(fw, fh);
    const float sx = (float)fw / pk::SCREEN_W, sy = (float)fh / pk::SCREEN_H;
    glScissor((int)(c.x * sx), (int)((pk::SCREEN_H - (c.y + c.h)) * sy), (int)(std::max(0, c.w) * sx + 0.5f),
              (int)(std::max(0, c.h) * sy + 0.5f));
}

}  // namespace

Color rgb(uint32_t hex, float alpha) {
    return Color{((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, alpha};
}

Color mix(const Color &a, const Color &b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

Texture texture_create(int w, int h, const uint8_t *rgba, bool smooth) {
    if (g_soft) return soft::texture_create(w, h, rgba);
    Texture t;
    t.w = w;
    t.h = h;
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    GLint f = smooth ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

void texture_update(Texture &t, int w, int h, const uint8_t *rgba) {
    if (g_soft) {
        soft::texture_update(t, w, h, rgba);
        return;
    }
    if (!t.id) {
        t = texture_create(w, h, rgba);
        return;
    }
    flush();  // Textur könnte im aktuellen Stapel stecken
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (w == t.w && h == t.h && g_upload_mode == 2) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, 0x80E1 /* GL_BGRA_EXT */, GL_UNSIGNED_BYTE, rgba);
    } else if (w == t.w && h == t.h && g_upload_mode == 0) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        t.w = w;
        t.h = h;
    }
}

void set_upload_mode(int mode) { g_upload_mode = mode; }

void texture_free(Texture &t) {
    if (g_soft) {
        soft::texture_free(t);
        return;
    }
    if (t.id) {
        flush();
        glDeleteTextures(1, &t.id);
    }
    t = Texture{};
}

bool init() {
    if (uint32_t *fb = pk::soft_framebuffer()) {
        g_soft = true;
        pk::log("gfx: Software-Zeichenweg (%dx%d)", pk::SCREEN_W, pk::SCREEN_H);
        return soft::init(fb, pk::SCREEN_W, pk::SCREEN_H);
    }
    if (!load(g_prog[SOLID], "swordfish/fpSolidColor.frag") ||
        !load(g_prog[IMAGE], "swordfish/fpAlphaTexture.frag")) {
        pk::log("gfx: Shader nicht ladbar");
        return false;
    }
    g_batch.reserve(6 * 4096);
    return true;
}

void begin(const Color &clear) {
    g_clips.clear();
    g_opacity.assign(1, 1.0f);
    if (g_soft) {
        soft::begin(clear);
        return;
    }
    int fw, fh;
    pk::framebuffer_size(fw, fh);
    glViewport(0, 0, fw, fh);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(clear.r, clear.g, clear.b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    g_calls = 0;
    g_clips.clear();
    g_opacity.assign(1, 1.0f);
}

void end() {
    if (g_soft) {
        soft::ensure_clear();  // nichts gezeichnet: trotzdem löschen
        g_last_calls = soft::draw_calls();
        return;
    }
    flush();
    g_last_calls = g_calls;
}

int draw_calls() { return g_last_calls; }

bool is_software() { return g_soft; }

void fullscreen_gradient(const Color &top, const Color &bottom) {
    if (g_soft) return soft::gradient(top, bottom);
    rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, bottom);
    vfade(0, 0, pk::SCREEN_W, pk::SCREEN_H, top, 1.0f, 0.0f);
}

void rect(float x, float y, float w, float h, const Color &c) {
    if (g_soft) return soft::rect(x, y, w, h, c.with_alpha(opacity()));
    quad(SOLID, 0, c.with_alpha(opacity()), x, y, w, h, 0, 0, 1, 1);
}

void rounded_rect(float x, float y, float w, float h, float r, const Color &col) {
    const Color c = col.with_alpha(opacity());
    if (g_soft) return soft::rounded_rect(x, y, w, h, r, c);
    if (c.a <= 0.002f) return;
    r = std::min(r, std::min(w, h) / 2.0f);
    if (r <= 0.5f) {
        quad(SOLID, 0, c, x, y, w, h, 0, 0, 1, 1);
        return;
    }
    quad(SOLID, 0, c, x + r, y, w - 2 * r, h, 0, 0, 1, 1);
    quad(SOLID, 0, c, x, y + r, r, h - 2 * r, 0, 0, 1, 1);
    quad(SOLID, 0, c, x + w - r, y + r, r, h - 2 * r, 0, 0, 1, 1);
    corner(x + r, y + r, r, 0, c);
    corner(x + w - r, y + r, r, 1, c);
    corner(x + w - r, y + h - r, r, 2, c);
    corner(x + r, y + h - r, r, 3, c);
}

void outline(float x, float y, float w, float h, float r, float t, const Color &col) {
    const Color c = col.with_alpha(opacity());
    if (g_soft) return soft::outline(x, y, w, h, r, t, c);
    if (c.a <= 0.002f) return;
    r = std::min(r, std::min(w, h) / 2.0f);
    // gerade Kanten
    quad(SOLID, 0, c, x + r, y, w - 2 * r, t, 0, 0, 1, 1);
    quad(SOLID, 0, c, x + r, y + h - t, w - 2 * r, t, 0, 0, 1, 1);
    quad(SOLID, 0, c, x, y + r, t, h - 2 * r, 0, 0, 1, 1);
    quad(SOLID, 0, c, x + w - t, y + r, t, h - 2 * r, 0, 0, 1, 1);
    if (r <= 0.5f) return;
    // Bögen als Ringsegmente
    const float cx[4] = {x + r, x + w - r, x + w - r, x + r};
    const float cy[4] = {y + r, y + r, y + h - r, y + h - r};
    const int seg = std::clamp((int)(r / 2.0f), 4, 16);
    for (int k = 0; k < 4; k++) {
        const float start = 3.14159265f * (1.0f + 0.5f * k);
        for (int i = 0; i < seg; i++) {
            float a0 = start + 0.5f * 3.14159265f * i / seg, a1 = start + 0.5f * 3.14159265f * (i + 1) / seg;
            float ox0 = cx[k] + r * std::cos(a0), oy0 = cy[k] + r * std::sin(a0);
            float ox1 = cx[k] + r * std::cos(a1), oy1 = cy[k] + r * std::sin(a1);
            float ix0 = cx[k] + (r - t) * std::cos(a0), iy0 = cy[k] + (r - t) * std::sin(a0);
            float ix1 = cx[k] + (r - t) * std::cos(a1), iy1 = cy[k] + (r - t) * std::sin(a1);
            tri(ox0, oy0, ox1, oy1, ix0, iy0, c);
            tri(ix0, iy0, ox1, oy1, ix1, iy1, c);
        }
    }
}

void image(const Texture &t, float x, float y, float w, float h, float alpha, float u0, float v0, float u1,
           float v1) {
    if (!t.valid()) return;
    if (g_soft) return soft::image(t.id, x, y, w, h, alpha * opacity(), u0, v0, u1, v1);
    quad(IMAGE, t.id, Color{1, 1, 1, alpha * opacity()}, x, y, w, h, u0, v0, u1, v1);
}

void image_cover(const Texture &t, float x, float y, float w, float h, float alpha) {
    if (!t.valid() || w <= 0 || h <= 0) return;
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    const float box = w / h, img = (float)t.w / (float)t.h;
    if (img > box) {
        float keep = box / img;
        u0 = (1 - keep) / 2;
        u1 = u0 + keep;
    } else {
        float keep = img / box;
        v0 = (1 - keep) / 2;
        v1 = v0 + keep;
    }
    image(t, x, y, w, h, alpha, u0, v0, u1, v1);
}

void image_quad(const Texture &t, const Point p[4], float alpha, float v0, float v1) {
    if (!t.valid()) return;
    if (g_soft) return soft::image_quad(t.id, p, alpha * opacity(), v0, v1);
    const Color c{1, 1, 1, alpha * opacity()};
    if (c.a <= 0.002f) return;
    use(IMAGE, t.id, c, 6);
    push_quad(vtxp(p[0].x, p[0].y, p[0].w, 0, v0), vtxp(p[1].x, p[1].y, p[1].w, 1, v0),
              vtxp(p[2].x, p[2].y, p[2].w, 1, v1), vtxp(p[3].x, p[3].y, p[3].w, 0, v1));
}

void solid_quad(const Point p[4], const Color &col) {
    const Color c = col.with_alpha(opacity());
    if (g_soft) return soft::solid_quad(p, c);
    if (c.a <= 0.002f) return;
    use(SOLID, 0, c, 6);
    push_quad(vtxp(p[0].x, p[0].y, p[0].w, 0, 0), vtxp(p[1].x, p[1].y, p[1].w, 0, 0),
              vtxp(p[2].x, p[2].y, p[2].w, 0, 0), vtxp(p[3].x, p[3].y, p[3].w, 0, 0));
}

void vfade(float x, float y, float w, float h, const Color &c, float a0, float a1) {
    if (g_soft) return soft::fade_rect(x, y, w, h, c.with_alpha(opacity()), a0, a1, true);
    quad(IMAGE, ramp(g_ramps_v, c, false).id, Color{1, 1, 1, c.a * opacity()}, x, y, w, h, 0.5f, ramp_coord(a0),
         0.5f, ramp_coord(a1));
}

void hfade(float x, float y, float w, float h, const Color &c, float a0, float a1) {
    if (g_soft) return soft::fade_rect(x, y, w, h, c.with_alpha(opacity()), a0, a1, false);
    quad(IMAGE, ramp(g_ramps_h, c, true).id, Color{1, 1, 1, c.a * opacity()}, x, y, w, h, ramp_coord(a0), 0.5f,
         ramp_coord(a1), 0.5f);
}

void vfade_quad(const Point p[4], const Color &col, float a0, float a1) {
    if (g_soft) return soft::fade_quad(p, col.with_alpha(opacity()), a0, a1);
    const Texture &t = ramp(g_ramps_v, col, false);
    const Color c{1, 1, 1, col.a * opacity()};
    if (c.a <= 0.002f) return;
    use(IMAGE, t.id, c, 6);
    float v0 = ramp_coord(a0), v1 = ramp_coord(a1);
    push_quad(vtxp(p[0].x, p[0].y, p[0].w, 0.5f, v0), vtxp(p[1].x, p[1].y, p[1].w, 0.5f, v0),
              vtxp(p[2].x, p[2].y, p[2].w, 0.5f, v1), vtxp(p[3].x, p[3].y, p[3].w, 0.5f, v1));
}

void clip_push(float x, float y, float w, float h) {
    Clip c{(int)std::floor(x), (int)std::floor(y), (int)std::ceil(w), (int)std::ceil(h)};
    if (!g_clips.empty()) {  // mit äußerem Ausschnitt schneiden
        const Clip &o = g_clips.back();
        int x0 = std::max(c.x, o.x), y0 = std::max(c.y, o.y);
        int x1 = std::min(c.x + c.w, o.x + o.w), y1 = std::min(c.y + c.h, o.y + o.h);
        c = Clip{x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
    g_clips.push_back(c);
    apply_clip();
}

void clip_pop() {
    if (!g_clips.empty()) g_clips.pop_back();
    apply_clip();
}

void opacity_push(float a) { g_opacity.push_back(g_opacity.back() * a); }

void opacity_pop() {
    if (g_opacity.size() > 1) g_opacity.pop_back();
}

void textured_rect(unsigned tex, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                   float alpha) {
    if (g_soft) return soft::image(tex, x, y, w, h, alpha * opacity(), u0, v0, u1, v1);
    quad(IMAGE, tex, Color{1, 1, 1, alpha * opacity()}, x, y, w, h, u0, v0, u1, v1);
}

}  // namespace gfx
