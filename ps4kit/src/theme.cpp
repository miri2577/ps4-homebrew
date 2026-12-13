#include "theme.h"

#include "pk.h"

#include <cmath>
#include <ctime>

namespace theme {

using gfx::Color;
using gfx::rgb;

const Color BG_TOP = rgb(0x0a3b8c);
const Color BG_BOTTOM = rgb(0x041838);
const Color TEXT = rgb(0xffffff);
const Color TEXT_DIM = rgb(0xc4d3ec);
const Color TEXT_FAINT = rgb(0x8ea3c7);
const Color ACCENT = rgb(0x3d9bff);
const Color PANEL = rgb(0xffffff, 0.08f);
const Color PANEL_FOCUS = rgb(0xffffff, 0.22f);
const Color DANGER = rgb(0xff5a5a);
const Color OK = rgb(0x5ad17a);

namespace {

Fonts g_fonts;

constexpr float PI = 3.14159265f;

void line(float x0, float y0, float x1, float y1, float t, const Color &c) {
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.01f) return;
    float nx = -dy / len * t / 2, ny = dx / len * t / 2;
    gfx::Point p[4] = {{x0 + nx, y0 + ny, 1}, {x1 + nx, y1 + ny, 1}, {x1 - nx, y1 - ny, 1}, {x0 - nx, y0 - ny, 1}};
    gfx::solid_quad(p, c);
}

void ring(float cx, float cy, float r, float t, const Color &c, int seg = 32) {
    for (int i = 0; i < seg; i++) {
        float a0 = 2 * PI * i / seg, a1 = 2 * PI * (i + 1) / seg;
        float o0x = cx + r * std::cos(a0), o0y = cy + r * std::sin(a0);
        float o1x = cx + r * std::cos(a1), o1y = cy + r * std::sin(a1);
        float i0x = cx + (r - t) * std::cos(a0), i0y = cy + (r - t) * std::sin(a0);
        float i1x = cx + (r - t) * std::cos(a1), i1y = cy + (r - t) * std::sin(a1);
        gfx::Point p[4] = {{o0x, o0y, 1}, {o1x, o1y, 1}, {i1x, i1y, 1}, {i0x, i0y, 1}};
        gfx::solid_quad(p, c);
    }
}

}  // namespace

bool load(Fonts &out) {
    // PS4-Systemschrift (SST) - Pfade je nach Firmware, sonst Inter.
    out.regular = font::load({"/preinst/common/font/SST-Roman.otf", "/system_ex/app/NPXS20001/font/SST-Roman.otf",
                              "/preinst/common/font/SSTJpPro-Regular.otf", pk::asset_path("Inter-Regular.ttf")});
    out.bold = font::load({"/preinst/common/font/SST-Medium.otf", "/system_ex/app/NPXS20001/font/SST-Medium.otf",
                           "/preinst/common/font/SSTJpPro-Medium.otf", pk::asset_path("Inter-SemiBold.ttf")});
    if (!out.bold) out.bold = out.regular;
    g_fonts = out;
    return out.regular != nullptr;
}

Fonts &fonts() { return g_fonts; }

void background(double t) {
    gfx::fullscreen_gradient(BG_TOP, BG_BOTTOM);
    // Wellen: übereinanderliegende, sanft verschobene Bänder
    const int cols = gfx::is_software() ? 24 : 48;  // CPU: gröbere Wellen reichen
    for (int band = 0; band < 3; band++) {
        float base = 640 + band * 70.0f;
        float amp = 46 - band * 10.0f;
        float speed = 0.10f + band * 0.04f;
        float alpha = 0.075f - band * 0.018f;
        for (int i = 0; i < cols; i++) {
            float x0 = pk::SCREEN_W * i / (float)cols, x1 = pk::SCREEN_W * (i + 1) / (float)cols;
            float ph = (float)t * speed;
            float y0 = base + amp * std::sin(x0 / 330.0f + ph * 2 * PI + band) +
                       amp * 0.4f * std::sin(x0 / 140.0f - ph * 3);
            float y1 = base + amp * std::sin(x1 / 330.0f + ph * 2 * PI + band) +
                       amp * 0.4f * std::sin(x1 / 140.0f - ph * 3);
            gfx::Point p[4] = {{x0, y0, 1}, {x1, y1, 1}, {x1, y1 + 140, 1}, {x0, y0 + 140, 1}};
            if (!gfx::is_software()) gfx::vfade_quad(p, rgb(0x8fc3ff), alpha * 1.6f, 0.0f);  // CPU: nur Linien
            line(x0, y0, x1, y1, 2.0f, rgb(0xcfe6ff, alpha * 3.0f));
        }
    }
}

void header(const std::string &title, const std::string &subtitle) {
    Fonts &f = g_fonts;
    font::draw(f.bold, 44, title, 96, 52, TEXT);
    if (!subtitle.empty()) {
        float w = font::width(f.bold, 44, title);
        font::draw(f.regular, 30, subtitle, 96 + w + 24, 60, TEXT_DIM);
    }
    time_t now = (time_t)pk::unix_time();
    struct tm lt;
    localtime_r(&now, &lt);
    char clock[16];
    strftime(clock, sizeof clock, "%H:%M", &lt);
    font::draw(f.regular, 34, clock, pk::SCREEN_W - 96, 56, TEXT, font::RIGHT);
}

void focus_frame(float x, float y, float w, float h, float radius, double t) {
    float pulse = 0.5f + 0.5f * std::sin((float)t * 3.2f);
    // weicher Schein nach außen
    for (int i = 4; i >= 1; i--) {
        float g = i * 3.0f;
        gfx::outline(x - g, y - g, w + 2 * g, h + 2 * g, radius + g, 3.0f,
                     rgb(0x9fd0ff, (0.05f + 0.04f * pulse) * (5 - i) / 4.0f));
    }
    gfx::outline(x - 4, y - 4, w + 8, h + 8, radius + 4, 4.0f, rgb(0xffffff, 0.85f + 0.15f * pulse));
}

void list_row(float x, float y, float w, float h, const std::string &label, const std::string &value, bool focused,
              double t, bool enabled) {
    Fonts &f = g_fonts;
    if (focused) {
        gfx::rounded_rect(x, y, w, h, 6, PANEL_FOCUS);
        gfx::hfade(x, y, w, h, rgb(0x9fd0ff), 0.18f, 0.0f);
        focus_frame(x, y, w, h, 6, t);
    } else {
        gfx::rect(x + 16, y + h - 1, w - 32, 1, rgb(0xffffff, 0.12f));
    }
    const Color tc = enabled ? TEXT : TEXT_FAINT;
    font::draw(f.regular, 32, label, x + 32, y + (h - 38) / 2, tc);
    if (!value.empty())
        font::draw(f.regular, 30, value, x + w - 32, y + (h - 36) / 2, enabled ? TEXT_DIM : TEXT_FAINT, font::RIGHT);
}

float button_icon(const std::string &which, float cx, float cy, float s, const Color &c) {
    const float r = s / 2;
    if (which == "x" || which == "o" || which == "t" || which == "s") {
        ring(cx, cy, r, 2.5f, c);
        const float k = r * 0.46f;
        if (which == "x") {
            line(cx - k, cy - k, cx + k, cy + k, 3, c);
            line(cx - k, cy + k, cx + k, cy - k, 3, c);
        } else if (which == "o") {
            ring(cx, cy, k * 1.05f, 3, c, 24);
        } else if (which == "t") {
            float a = k * 1.15f;
            line(cx, cy - a, cx + a * 0.95f, cy + a * 0.65f, 3, c);
            line(cx + a * 0.95f, cy + a * 0.65f, cx - a * 0.95f, cy + a * 0.65f, 3, c);
            line(cx - a * 0.95f, cy + a * 0.65f, cx, cy - a, 3, c);
        } else {
            gfx::outline(cx - k, cy - k, 2 * k, 2 * k, 1, 3, c);
        }
        return s;
    }
    // Schultertasten / Options als abgerundetes Schild mit Beschriftung
    Fonts &f = g_fonts;
    std::string label = which == "opt" ? "OPTIONS" : which;
    float tw = font::width(f.bold, s * 0.5f, label);
    float w = tw + s * 0.6f;
    gfx::outline(cx - r, cy - r * 0.8f, w, s * 0.8f, s * 0.25f, 2.5f, c);
    font::draw(f.bold, s * 0.5f, label, cx - r + w / 2, cy - s * 0.31f, c, font::CENTER);
    return w;
}

void hints(const std::vector<std::pair<std::string, std::string>> &items) {
    Fonts &f = g_fonts;
    float x = pk::SCREEN_W - 96, y = pk::SCREEN_H - 70;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        float tw = font::width(f.regular, 28, it->second);
        x -= tw;
        font::draw(f.regular, 28, it->second, x, y - 17, TEXT_DIM);
        x -= 12;
        // Breite des Symbols bestimmen: runde Tasten 36, Schilder breiter
        float iw = 36;
        if (!(it->first == "x" || it->first == "o" || it->first == "t" || it->first == "s")) {
            std::string label = it->first == "opt" ? "OPTIONS" : it->first;
            iw = font::width(f.bold, 18, label) + 36 * 0.6f;
        }
        button_icon(it->first, x - iw + 18, y, 36, TEXT_DIM);
        x -= iw + 40;
    }
}

void spinner(float cx, float cy, float r, double t, const Color &c) {
    const int n = 12;
    for (int i = 0; i < n; i++) {
        float a = 2 * PI * i / n;
        float phase = std::fmod((float)t * 1.4f + 1.0f - i / (float)n, 1.0f);
        float alpha = 0.15f + 0.85f * (1 - phase) * (1 - phase);
        line(cx + std::cos(a) * r * 0.55f, cy + std::sin(a) * r * 0.55f, cx + std::cos(a) * r, cy + std::sin(a) * r,
             r * 0.16f, c.with_alpha(alpha));
    }
}

void center_message(const std::string &title, const std::string &detail, bool spin, double t) {
    Fonts &f = g_fonts;
    float y = pk::SCREEN_H / 2 - 60;
    if (spin) {
        spinner(pk::SCREEN_W / 2, y - 40, 34, t, TEXT);
        y += 30;
    }
    font::draw(f.bold, 40, title, pk::SCREEN_W / 2, y, TEXT, font::CENTER);
    if (!detail.empty()) {
        auto lines = font::wrap(f.regular, 30, detail, 1100, 4);
        for (size_t i = 0; i < lines.size(); i++)
            font::draw(f.regular, 30, lines[i], pk::SCREEN_W / 2, y + 64 + i * 40, TEXT_DIM, font::CENTER);
    }
}

void dialog(const std::string &title, const std::string &text, const std::vector<std::string> &buttons, int focused,
            double t) {
    Fonts &f = g_fonts;
    gfx::rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, rgb(0x000000, 0.55f));
    auto lines = font::wrap(f.regular, 30, text, 900, 8);
    float w = 1040, h = 150 + lines.size() * 40 + (buttons.empty() ? 0 : 110);
    float x = (pk::SCREEN_W - w) / 2, y = (pk::SCREEN_H - h) / 2;
    gfx::rounded_rect(x, y, w, h, 10, rgb(0x0d2a5a, 0.97f));
    gfx::vfade(x, y, w, 120, rgb(0x2f6fd0), 0.35f, 0.0f);
    gfx::outline(x, y, w, h, 10, 1.5f, rgb(0xffffff, 0.25f));
    font::draw(f.bold, 38, title, x + 70, y + 46, TEXT);
    for (size_t i = 0; i < lines.size(); i++) font::draw(f.regular, 30, lines[i], x + 70, y + 116 + i * 40, TEXT_DIM);
    float bw = 300, bh = 64, gap = 30;
    float total = buttons.size() * bw + (buttons.size() > 0 ? (buttons.size() - 1) * gap : 0);
    float bx = x + (w - total) / 2, by = y + h - bh - 40;
    for (size_t i = 0; i < buttons.size(); i++) {
        bool foc = (int)i == focused;
        gfx::rounded_rect(bx, by, bw, bh, 8, foc ? rgb(0xffffff, 0.92f) : rgb(0xffffff, 0.12f));
        if (foc) focus_frame(bx, by, bw, bh, 8, t);
        font::draw(f.bold, 30, buttons[i], bx + bw / 2, by + 13, foc ? rgb(0x0d2a5a) : TEXT, font::CENTER);
        bx += bw + gap;
    }
}

void lock_icon(float cx, float cy, float s, const Color &c) {
    // Bügel
    float bw = s * 0.56f, bt = s * 0.11f;
    float top = cy - s * 0.5f;
    gfx::outline(cx - bw / 2, top, bw, s * 0.62f, bw / 2, bt, c);
    // Körper
    float w = s * 0.8f, h = s * 0.58f;
    gfx::rounded_rect(cx - w / 2, cy - s * 0.08f, w, h, s * 0.1f, c);
    // Schlüsselloch
    gfx::rounded_rect(cx - s * 0.05f, cy + s * 0.06f, s * 0.1f, s * 0.22f, s * 0.05f, rgb(0x000000, 0.45f));
}

}  // namespace theme
