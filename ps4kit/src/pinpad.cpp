// Ziffernblock im PS4-Stil (3 x 4 Tasten: 1-9, Löschen, 0, OK).
// Steuerung: Steuerkreuz/Stick wählen, ✕ drücken, □ löschen, OPTIONS/R2 OK, ○ abbrechen.
#include "pinpad.h"

#include "font.h"
#include "gfx.h"
#include "input.h"
#include "theme.h"

#include <cmath>

namespace pinpad {

namespace {
using gfx::Color;
const char *LABEL[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "\xE2\x86\x90", "0", "OK"};  // ← = löschen
const float KEY_W = 150, KEY_H = 100, GAP = 16, PAD = 39;
const float WIN_W = 3 * KEY_W + 2 * GAP + 2 * PAD;
const float WIN_H = 40 + 96 + 84 + 26 + 4 * KEY_H + 3 * GAP + 40;
}  // namespace

int run(const std::string &title, std::string &pin, int max_len, void (*background)(void *), void *ctx) {
    std::string buf;
    int sel = 0;
    pk::Input in;
    in.update(pk::poll(), pk::now());
    in.swallow();
    auto &f = theme::fonts();
    const float wx = (pk::SCREEN_W - WIN_W) / 2, wy = (pk::SCREEN_H - WIN_H) / 2 - 20;
    double opened = pk::now();
    int result = -1;
    while (result < 0 && !pk::should_quit()) {
        in.update(pk::poll(), pk::now());
        double t = pk::now();
        int r = sel / 3, c = sel % 3;
        if (in.repeat(pk::BTN_UP)) r = (r + 3) % 4;
        if (in.repeat(pk::BTN_DOWN)) r = (r + 1) % 4;
        if (in.repeat(pk::BTN_LEFT)) c = (c + 2) % 3;
        if (in.repeat(pk::BTN_RIGHT)) c = (c + 1) % 3;
        sel = r * 3 + c;
        auto add = [&](char d) {
            if ((int)buf.size() < max_len) buf += d;
        };
        if (in.pressed(pk::BTN_CROSS)) {
            if (sel < 9) add((char)('1' + sel));
            else if (sel == 10) add('0');
            else if (sel == 9) { if (!buf.empty()) buf.pop_back(); }
            else if (!buf.empty()) result = 1;
        }
        if (in.repeat(pk::BTN_SQUARE) && !buf.empty()) buf.pop_back();
        if ((in.pressed(pk::BTN_OPTIONS) || in.pressed(pk::BTN_R2)) && !buf.empty()) result = 1;
        if (in.pressed(pk::BTN_CIRCLE)) result = 0;

        float k = std::min(1.0, (t - opened) / 0.15);  // kurz einblenden
        gfx::begin(theme::BG_BOTTOM);
        if (background) background(ctx);
        gfx::rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, Color{0, 0.02f, 0.08f, 0.62f * k});
        // Schatten + Fenster
        for (int i = 1; i <= 4; i++)
            gfx::rounded_rect(wx - i * 6, wy - i * 6 + 14, WIN_W + i * 12, WIN_H + i * 12, 28 + i * 6,
                              Color{0, 0, 0, 0.07f * k});
        gfx::rounded_rect(wx, wy, WIN_W, WIN_H, 28, Color{0.07f, 0.13f, 0.25f, 0.97f * k});
        gfx::outline(wx, wy, WIN_W, WIN_H, 28, 2, Color{1, 1, 1, 0.18f * k});
        gfx::opacity_push(k);
        float y = wy + 40;
        theme::lock_icon(wx + WIN_W / 2, y + 18, 36, theme::TEXT_DIM);
        y += 50;
        font::draw(f.bold, 30, font::ellipsize(f.bold, 30, title, WIN_W - 60), wx + WIN_W / 2, y, theme::TEXT,
                   font::CENTER);
        y += 46 + 20;
        // Punkte: eingegebene gefüllt, mindestens 4 Plätze
        int slots = std::max(4, (int)buf.size() + ((int)buf.size() < max_len ? 1 : 0));
        slots = std::min(slots, max_len);
        const float D = 26, DG = 22;
        float dx = wx + (WIN_W - (slots * D + (slots - 1) * DG)) / 2;
        for (int i = 0; i < slots; i++) {
            float cx = dx + i * (D + DG);
            if (i < (int)buf.size()) gfx::rounded_rect(cx, y, D, D, D / 2, theme::TEXT);
            else gfx::outline(cx, y, D, D, D / 2, 2.5f, Color{1, 1, 1, 0.45f});
        }
        y += D + 50;
        for (int i = 0; i < 12; i++) {
            float kx = wx + PAD + (i % 3) * (KEY_W + GAP), ky = y + (i / 3) * (KEY_H + GAP);
            bool foc = i == sel;
            Color bg = foc ? Color{1, 1, 1, 0.94f} : i == 11 ? Color{0.18f, 0.44f, 0.82f, 0.9f} : Color{1, 1, 1, 0.10f};
            gfx::rounded_rect(kx, ky, KEY_W, KEY_H, 14, bg);
            if (foc) theme::focus_frame(kx, ky, KEY_W, KEY_H, 14, t);
            float px = i < 9 || i == 10 ? 46 : 36;
            font::draw(f.bold, px, LABEL[i], kx + KEY_W / 2, ky + (KEY_H - font::line_height(f.bold, px)) / 2,
                       foc ? Color{0.05f, 0.16f, 0.35f, 1} : theme::TEXT, font::CENTER);
        }
        gfx::opacity_pop();
        theme::hints({{"x", "Eingeben"}, {"s", "Löschen"}, {"opt", "OK"}, {"o", "Abbrechen"}});
        gfx::end();
        pk::present();
    }
    if (result == 1) pin = buf;
    return result < 0 ? 0 : result;
}

}  // namespace pinpad
