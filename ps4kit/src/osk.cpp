// Eigene Bildschirmtastatur im PS4-Stil. Ersetzt den System-Dialog
// (sceImeDialog), der auf der Slim mit GoldHEN beim ersten Zeichen abbricht.
//
// Steuerung: Steuerkreuz/Stick wählen, ✕ Taste drücken, □ löschen,
// △ Leerzeichen, L1 Umschalt, R1 Sonderzeichen, R2/OPTIONS fertig, ○ abbrechen.
#include "osk.h"

#include "font.h"
#include "gfx.h"
#include "input.h"
#include "theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace osk {

namespace {

using gfx::Color;

// Je Ebene 4 Zeilen à 11 Zeichen (UTF-8)
const char *LOWER[4][11] = {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "ß"},
                            {"q", "w", "e", "r", "t", "z", "u", "i", "o", "p", "ü"},
                            {"a", "s", "d", "f", "g", "h", "j", "k", "l", "ö", "ä"},
                            {"y", "x", "c", "v", "b", "n", "m", "-", "_", ".", "@"}};
const char *UPPER[4][11] = {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "ß"},
                            {"Q", "W", "E", "R", "T", "Z", "U", "I", "O", "P", "Ü"},
                            {"A", "S", "D", "F", "G", "H", "J", "K", "L", "Ö", "Ä"},
                            {"Y", "X", "C", "V", "B", "N", "M", "-", "_", ".", "@"}};
const char *SYMBOL[4][11] = {{"!", "\"", "§", "$", "%", "&", "/", "(", ")", "=", "?"},
                             {"+", "*", "#", "'", ":", ";", ",", "<", ">", "|", "\\"},
                             {"~", "^", "{", "}", "[", "]", "€", "°", "`", "´", "µ"},
                             {"-", "_", ".", "@", "²", "³", "é", "è", "à", "ç", "ñ"}};

// Letzte Zeile: Sondertasten (Breite in Tastenbreiten)
enum Special { SHIFT, SYMBOLS, SPACE, BACKSPACE, DONE, SPECIAL_COUNT };
const char *SPECIAL_LABEL[SPECIAL_COUNT] = {"Umschalt", "Sonderz.", "Leerzeichen", "Löschen", "Fertig"};
const int SPECIAL_SPAN[SPECIAL_COUNT] = {2, 2, 3, 2, 2};

const float KEY_W = 112, KEY_H = 84, GAP = 10;

int codepoints(const std::string &s) {
    int n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) n++;
    return n;
}

void pop_codepoint(std::string &s) {
    while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

// Spalte der Sondertaste unter Spalte c (für die Navigation)
int special_at(int col) {
    int x = 0;
    for (int i = 0; i < SPECIAL_COUNT; i++) {
        x += SPECIAL_SPAN[i];
        if (col < x) return i;
    }
    return SPECIAL_COUNT - 1;
}

int special_col(int s) {
    int x = 0;
    for (int i = 0; i < s; i++) x += SPECIAL_SPAN[i];
    return x + SPECIAL_SPAN[s] / 2;
}

}  // namespace

int run(const std::string &title, std::string &text, bool password, int max_len) {
    std::string buf = text;
    int row = 1, col = 0;  // row 4 = Sondertasten
    bool shift = false, symbols = false;
    pk::Input in;
    // Taste, die das Öffnen ausgelöst hat, nicht gleich als Eingabe werten
    in.update(pk::poll(), pk::now());
    in.swallow();
    auto &f = theme::fonts();
    const float total_w = 11 * KEY_W + 10 * GAP;
    const float x0 = (pk::SCREEN_W - total_w) / 2, y0 = 470;
    int result = -1;
    while (result < 0 && !pk::should_quit()) {
        in.update(pk::poll(), pk::now());
        double t = pk::now();
        if (in.repeat(pk::BTN_UP)) row = (row + 4) % 5;
        if (in.repeat(pk::BTN_DOWN)) row = (row + 1) % 5;
        if (in.repeat(pk::BTN_LEFT)) {
            if (row == 4) col = special_col((special_at(col) + SPECIAL_COUNT - 1) % SPECIAL_COUNT);
            else col = (col + 10) % 11;
        }
        if (in.repeat(pk::BTN_RIGHT)) {
            if (row == 4) col = special_col((special_at(col) + 1) % SPECIAL_COUNT);
            else col = (col + 1) % 11;
        }
        auto add = [&](const std::string &s) {
            if (codepoints(buf) < max_len) buf += s;
        };
        if (in.pressed(pk::BTN_CROSS)) {
            if (row < 4) {
                const char *(*layer)[11] = symbols ? SYMBOL : shift ? UPPER : LOWER;
                add(layer[row][col]);
                if (shift && !symbols) shift = false;  // Umschalt gilt für ein Zeichen
            } else {
                switch (special_at(col)) {
                case SHIFT: shift = !shift; symbols = false; break;
                case SYMBOLS: symbols = !symbols; break;
                case SPACE: add(" "); break;
                case BACKSPACE: pop_codepoint(buf); break;
                case DONE: result = 1; break;
                }
            }
        }
        if (in.repeat(pk::BTN_SQUARE)) pop_codepoint(buf);
        if (in.pressed(pk::BTN_TRIANGLE)) add(" ");
        if (in.pressed(pk::BTN_L1)) { shift = !shift; symbols = false; }
        if (in.pressed(pk::BTN_R1)) symbols = !symbols;
        if (in.pressed(pk::BTN_R2) || in.pressed(pk::BTN_OPTIONS)) result = 1;
        if (in.pressed(pk::BTN_CIRCLE)) result = 0;

        gfx::begin(theme::BG_BOTTOM);
        theme::background(t);
        theme::header(title);
        // Eingabefeld
        const float fx = x0, fy = 250, fw = total_w, fh = 110;
        gfx::rounded_rect(fx, fy, fw, fh, 12, theme::PANEL);
        gfx::outline(fx, fy, fw, fh, 12, 2, Color{1, 1, 1, 0.35f});
        std::string shown = password ? std::string(codepoints(buf), '*') : buf;
        float tw = font::width(f.regular, 46, shown);
        float tx = fx + 36 - std::max(0.0f, tw - (fw - 90));  // langes Ende sichtbar halten
        gfx::clip_push(fx + 20, fy, fw - 40, fh);
        font::draw(f.regular, 46, shown, tx, fy + 28, theme::TEXT);
        if (std::fmod(t, 1.0) < 0.6) gfx::rect(tx + tw + 4, fy + 26, 3, 58, theme::TEXT);
        gfx::clip_pop();
        char count[32];
        snprintf(count, sizeof count, "%d / %d", codepoints(buf), max_len);
        font::draw(f.regular, 24, count, fx + fw, fy + fh + 12, theme::TEXT_FAINT, font::RIGHT);

        // Tasten
        const char *(*layer)[11] = symbols ? SYMBOL : shift ? UPPER : LOWER;
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 11; c++) {
                float kx = x0 + c * (KEY_W + GAP), ky = y0 + r * (KEY_H + GAP);
                bool foc = r == row && c == col;
                gfx::rounded_rect(kx, ky, KEY_W, KEY_H, 10, foc ? Color{1, 1, 1, 0.92f} : Color{1, 1, 1, 0.10f});
                if (foc) theme::focus_frame(kx, ky, KEY_W, KEY_H, 10, t);
                font::draw(f.bold, 38, layer[r][c], kx + KEY_W / 2, ky + 19,
                           foc ? Color{0.05f, 0.16f, 0.35f, 1} : theme::TEXT, font::CENTER);
            }
        float kx = x0, ky = y0 + 4 * (KEY_H + GAP);
        for (int s = 0; s < SPECIAL_COUNT; s++) {
            float kw = SPECIAL_SPAN[s] * KEY_W + (SPECIAL_SPAN[s] - 1) * GAP;
            bool foc = row == 4 && special_at(col) == s;
            bool on = (s == SHIFT && shift) || (s == SYMBOLS && symbols);
            Color bg = foc ? Color{1, 1, 1, 0.92f} : s == DONE ? Color{0.18f, 0.44f, 0.82f, 0.9f}
                       : on ? Color{1, 1, 1, 0.30f} : Color{1, 1, 1, 0.16f};
            gfx::rounded_rect(kx, ky, kw, KEY_H, 10, bg);
            if (foc) theme::focus_frame(kx, ky, kw, KEY_H, 10, t);
            font::draw(f.bold, 30, SPECIAL_LABEL[s], kx + kw / 2, ky + 24,
                       foc ? Color{0.05f, 0.16f, 0.35f, 1} : theme::TEXT, font::CENTER);
            kx += kw + GAP;
        }
        theme::hints({{"x", "Eingeben"}, {"s", "Löschen"}, {"t", "Leerzeichen"}, {"L1", "Umschalt"},
                      {"R1", "Sonderz."}, {"opt", "Fertig"}, {"o", "Abbrechen"}});
        gfx::end();
        pk::present();
    }
    if (result == 1) text = buf;
    return result < 0 ? 0 : result;
}

}  // namespace osk
