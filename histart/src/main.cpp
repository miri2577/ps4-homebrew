// HiStart - eigener Starter für die PS4 im Stil von HiFlix.
//
// Zeigt die installierten Spiele und Apps als Raster oder Coverflow, die
// Ordner der PS4-Bibliothek als Reiter, gesperrte Titel (PinLock) mit Schloss.
// ✕ startet den Titel über sceSystemServiceLaunchApp; die PIN fragt danach
// wie gewohnt das PinLock-Plugin im Spiel ab.

#include "../../pinlock/app/src/games.h"
extern "C" {
#include "../../pinlock/common/pinlock_config.h"
}

#include "font.h"
#include "gfx.h"
#include "image.h"
#include "input.h"
#include "jobs.h"
#include "pk.h"
#include "system.h"
#include "theme.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

using gfx::rgb;
using pk::approach;

namespace {

const char *SELF_ID = "HSTR00001";
const char *PINLOCK_CFG = "/data/pinlock/config.ini";

// Raster
constexpr int COLS = 6;
constexpr float TILE = 250, GAP_X = 44, GAP_Y = 104;
constexpr float GRID_X = (pk::SCREEN_W - (COLS * TILE + (COLS - 1) * GAP_X)) / 2;
constexpr float GRID_Y = 240;

struct Tab {
    std::string name;
    std::vector<int> games;  // Indizes in lib.games
};

struct Dialog {
    bool open = false;
    std::string title, text;
    std::vector<std::string> buttons;
    int focus = 0;
    std::function<void(int)> done;
};

// Bilder von der Konsole (icon0/pic0), im Hintergrund dekodiert
struct Pic {
    gfx::Texture tex;
    bool loading = false, failed = false;
    double loaded_at = 0, used_at = 0;
    bool big = false;
    float alpha(double now) const {
        float a = (float)((now - loaded_at) / 0.25);
        return a < 0 ? 0 : a > 1 ? 1 : a;
    }
};

struct App {
    Library lib;
    bool loaded = false;
    pl_config locks;
    bool locks_ok = false;
    std::vector<Tab> tabs;
    int tab = 0;
    std::vector<int> focus;
    std::vector<float> scroll, flow;
    float tab_x = 0;
    bool coverflow = false;

    pk::Input input;
    double t = 0, dt = 0;
    jobs::Pool *pool = nullptr;
    std::map<std::string, Pic> pics;
    std::string backdrop, backdrop_prev;
    double backdrop_since = 0;

    Dialog dialog;
    std::string toast;
    double toast_until = 0;
    bool quit = false;
};

App *g_app = nullptr;

// --- Einstellungen ------------------------------------------------------------------

std::string config_path() { return pk::data_path("config.txt"); }

void load_config(App &a) {
    std::string s;
    if (pk::read_file(config_path(), s)) a.coverflow = s.find("coverflow=1") != std::string::npos;
}

void save_config(App &a) { pk::write_file(config_path(), std::string("coverflow=") + (a.coverflow ? "1" : "0") + "\n"); }

// --- Bilder -----------------------------------------------------------------------------

std::string meta_dir(const Game &g) { return pk::sys_path("/user/appmeta/" + g.id); }

const Pic *picture(App &a, const std::string &path, int max_w, bool big) {
    if (path.empty()) return nullptr;
    Pic &p = a.pics[path];
    p.used_at = a.t;
    p.big = big;
    if (p.tex.id) return &p;
    if (p.loading || p.failed) return nullptr;
    p.loading = true;
    a.pool->post(
        [path, max_w]() {
            auto px = std::make_shared<image::Pixels>(image::load_file(path, max_w, max_w));
            jobs::post_main([path, px]() {
                Pic &p = g_app->pics[path];
                p.loading = false;
                if (!px->ok()) {
                    p.failed = true;
                    return;
                }
                p.tex = gfx::texture_create(px->w, px->h, px->rgba.data());
                p.loaded_at = g_app->t;
            });
        },
        big);
    return nullptr;
}

// Große Hintergründe: höchstens 4 im Speicher
void trim_pictures(App &a) {
    std::vector<std::pair<double, std::string>> big;
    for (auto &kv : a.pics)
        if (kv.second.big && kv.second.tex.id) big.push_back({kv.second.used_at, kv.first});
    if (big.size() <= 4) return;
    std::sort(big.begin(), big.end());
    for (size_t i = 0; i + 4 < big.size(); i++) {
        Pic &p = a.pics[big[i].second];
        gfx::texture_free(p.tex);
        a.pics.erase(big[i].second);
    }
}

// --- Bibliothek ---------------------------------------------------------------------------

void build_tabs(App &a) {
    a.tabs.clear();
    std::vector<int> all;
    for (size_t i = 0; i < a.lib.games.size(); i++) {
        const Game &g = a.lib.games[i];
        if (g.id == SELF_ID || g.icon.empty()) continue;  // nicht installierte Einträge
        all.push_back((int)i);
    }
    auto by_name = [&](int x, int y) { return strcasecmp(a.lib.games[x].name.c_str(), a.lib.games[y].name.c_str()) < 0; };
    std::sort(all.begin(), all.end(), by_name);
    a.tabs.push_back({"Alle", all});
    std::vector<Folder> folders = a.lib.folders;
    std::sort(folders.begin(), folders.end(), [](const Folder &x, const Folder &y) { return x.name < y.name; });
    for (const Folder &f : folders) {
        Tab t{f.name.empty() ? "Ordner" : f.name, {}};
        for (int i : all)
            if (std::find(f.members.begin(), f.members.end(), a.lib.games[i].id) != f.members.end()) t.games.push_back(i);
        if (!t.games.empty()) a.tabs.push_back(t);
    }
    a.tab = std::min(a.tab, (int)a.tabs.size() - 1);
    a.focus.assign(a.tabs.size(), 0);
    a.scroll.assign(a.tabs.size(), 0);
    a.flow.assign(a.tabs.size(), 0);
}

void load_library(App &a) {
    a.loaded = false;
    a.pool->post([]() {
        auto lib = std::make_shared<Library>(::load_library(pk::data_path("")));
        jobs::post_main([lib]() {
            App &a = *g_app;
            a.lib = *lib;
            a.loaded = true;
            a.locks_ok = pl_config_load(&a.locks, pk::sys_path(PINLOCK_CFG).c_str());
            pk::log("Bibliothek: %zu Titel, %zu Ordner (Quelle %s)", a.lib.games.size(), a.lib.folders.size(),
                    a.lib.source.c_str());
            build_tabs(a);
        });
    });
}

const Game *focused_game(App &a) {
    if (a.tabs.empty()) return nullptr;
    Tab &t = a.tabs[a.tab];
    if (t.games.empty()) return nullptr;
    return &a.lib.games[t.games[std::min(a.focus[a.tab], (int)t.games.size() - 1)]];
}

bool is_locked(App &a, const Game &g) { return a.locks_ok && pl_is_locked(&a.locks, g.id.c_str()); }

void show_toast(App &a, const std::string &text, double secs = 3) {
    a.toast = text;
    a.toast_until = a.t + secs;
}

void show_dialog(App &a, const std::string &title, const std::string &text, std::vector<std::string> buttons,
                 std::function<void(int)> done = nullptr) {
    a.dialog = Dialog{true, title, text, std::move(buttons), 0, std::move(done)};
}

void start_game(App &a, const Game &g) {
    show_toast(a, "Starte " + g.name + " …");
    int rc = pk::launch_app(g.id);
    if (rc != 0) {
        char code[32];
        snprintf(code, sizeof code, "0x%08X", (unsigned)rc);
        show_dialog(a, "Start fehlgeschlagen", g.name + " ließ sich nicht starten (Code " + code + ").", {"OK"});
    }
}

// --- Zeichnen -----------------------------------------------------------------------------

void draw_backdrop(App &a, const Game *g, float strength) {
    std::string path = g ? meta_dir(*g) + "/pic0.png" : "";
    if (path != a.backdrop) {
        a.backdrop_prev = a.backdrop;
        a.backdrop = path;
        a.backdrop_since = a.t;
    }
    auto one = [&](const std::string &p, float alpha) {
        if (p.empty() || alpha <= 0.01f) return;
        const Pic *img = picture(a, p, 1280, true);
        if (img) gfx::image_cover(img->tex, 0, 0, pk::SCREEN_W, pk::SCREEN_H, alpha * img->alpha(a.t) * strength);
    };
    // Kurz warten, damit schnelles Blättern nicht jedes Bild lädt
    if (a.t - a.backdrop_since < 0.25) {
        one(a.backdrop_prev, 1);
    } else {
        const Pic *cur = picture(a, a.backdrop, 1280, true);
        auto it = a.pics.find(a.backdrop);
        if (!cur && it != a.pics.end() && it->second.failed) {
            // kein Titelbild: altes ausblenden
            one(a.backdrop_prev, std::max(0.0f, 1 - (float)(a.t - a.backdrop_since - 0.25) / 0.4f));
        } else if (!cur) {
            one(a.backdrop_prev, 1);
        } else {
            float k = std::min(1.0f, cur->alpha(a.t));
            one(a.backdrop_prev, 1 - k);
            one(a.backdrop, 1);
        }
    }
    gfx::hfade(0, 0, pk::SCREEN_W * 0.75f, pk::SCREEN_H, rgb(0x041838), 0.9f * strength, 0.3f * strength);
    gfx::rect(pk::SCREEN_W * 0.75f, 0, pk::SCREEN_W * 0.25f, pk::SCREEN_H, rgb(0x041838, 0.3f * strength));
    gfx::vfade(0, pk::SCREEN_H * 0.45f, pk::SCREEN_W, pk::SCREEN_H * 0.55f, rgb(0x041838), 0, 0.95f * strength);
    gfx::vfade(0, 0, pk::SCREEN_W, 220, rgb(0x041838), 0.75f * strength, 0);
}

void lock_badge(float x, float y, float s) {
    gfx::rounded_rect(x, y, s, s, s / 2, rgb(0x0c2a5c, 0.92f));
    theme::lock_icon(x + s / 2, y + s / 2, s * 0.52f, theme::TEXT);
}

// Spielbild (icon0) mit Platzhalter
void draw_icon(App &a, const Game &g, float x, float y, float s, float alpha, bool urgent) {
    const Pic *img = urgent ? picture(a, g.icon, 320, false) : nullptr;
    float ia = img ? img->alpha(a.t) : 0;
    if (ia < 1) {
        gfx::rounded_rect(x, y, s, s, 8, rgb(0x16336a, 0.95f * alpha));
        auto &f = theme::fonts();
        float px = std::max(20.0f, s * 0.1f);
        auto lines = font::wrap(f.bold, px, g.name, s - 28, 4);
        float ly = y + s / 2 - lines.size() * font::line_height(f.bold, px) / 2;
        for (auto &l : lines) {
            font::draw(f.bold, px, l, x + s / 2, ly, theme::TEXT.with_alpha(alpha * (1 - ia)), font::CENTER);
            ly += font::line_height(f.bold, px);
        }
    }
    if (img) gfx::image(img->tex, x, y, s, s, alpha * ia);
}

void draw_tabs(App &a) {
    auto &f = theme::fonts();
    float x = 96;
    float target_x = 0, target_w = 0;
    // Reiter, die nicht passen, werden links weggeschoben
    float total = 0;
    for (auto &t : a.tabs) total += font::width(f.bold, 40, t.name) + 56;
    float shift = 0;
    if (total > 1150) {
        float before = 0;
        for (int i = 0; i < a.tab; i++) before += font::width(f.bold, 40, a.tabs[i].name) + 56;
        shift = std::max(0.0f, std::min(before - 300, total - 1150));
    }
    x -= shift;
    gfx::clip_push(60, 0, 1250, 140);
    for (int i = 0; i < (int)a.tabs.size(); i++) {
        float w = font::width(f.bold, 40, a.tabs[i].name);
        bool on = i == a.tab;
        font::draw(on ? f.bold : f.regular, 40, a.tabs[i].name, x, 56, on ? theme::TEXT : theme::TEXT_FAINT);
        if (on) {
            target_x = x;
            target_w = w;
        }
        x += w + 56;
    }
    if (a.tab_x == 0) a.tab_x = target_x;
    a.tab_x = approach(a.tab_x, target_x, a.dt, 16);
    gfx::rounded_rect(a.tab_x, 114, target_w, 4, 2, theme::TEXT);
    gfx::clip_pop();
    time_t now = (time_t)pk::unix_time();
    struct tm lt;
    localtime_r(&now, &lt);
    char clock[16];
    strftime(clock, sizeof clock, "%H:%M", &lt);
    float cw = font::width(f.regular, 34, clock);
    font::draw(f.regular, 34, clock, pk::SCREEN_W - 96, 58, theme::TEXT, font::RIGHT);
    if (!a.tabs.empty()) {
        size_t n = a.tabs[a.tab].games.size();
        std::string ctx = std::to_string(n) + (n == 1 ? " Titel" : " Titel");
        font::draw(f.regular, 28, ctx, pk::SCREEN_W - 96 - cw - 48, 64, theme::TEXT_DIM, font::RIGHT);
    }
}

void draw_grid(App &a) {
    auto &f = theme::fonts();
    Tab &tb = a.tabs[a.tab];
    const Game *fg = focused_game(a);
    draw_backdrop(a, fg, 0.6f);
    const int n = (int)tb.games.size();
    const int row = a.focus[a.tab] / COLS;
    a.scroll[a.tab] = approach(a.scroll[a.tab], (float)std::max(0, row - 1), a.dt, 12);
    const float row_h = TILE + GAP_Y;
    const float base_y = GRID_Y - a.scroll[a.tab] * row_h;
    gfx::clip_push(0, 150, pk::SCREEN_W, pk::SCREEN_H - 150);
    int first_row = std::max(0, (int)a.scroll[a.tab] - 1), last_row = (int)a.scroll[a.tab] + 4;
    for (int i = first_row * COLS; i < std::min(n, (last_row + 1) * COLS); i++) {
        int r = i / COLS, c = i % COLS;
        const Game &g = a.lib.games[tb.games[i]];
        float x = GRID_X + c * (TILE + GAP_X), y = base_y + r * row_h;
        if (y > pk::SCREEN_H || y + TILE < 150) continue;
        bool focus = i == a.focus[a.tab] && !a.dialog.open;
        float s = focus ? TILE * 1.08f : TILE;
        float px = x - (s - TILE) / 2, py = y - (s - TILE) / 2;
        if (focus) gfx::rounded_rect(px + 6, py + 14, s, s, 10, rgb(0, 0.45f));
        draw_icon(a, g, px, py, s, focus ? 1.0f : 0.88f, true);
        if (is_locked(a, g)) lock_badge(px + s - 56, py + 10, 46);
        if (focus) {
            theme::focus_frame(px, py, s, s, 8, a.t);
            std::string t = font::ellipsize(f.bold, 28, g.name, TILE + GAP_X * 2 - 10);
            font::draw(f.bold, 28, t, x + TILE / 2, py + s + 18, theme::TEXT, font::CENTER);
        }
    }
    gfx::clip_pop();
    int rows = (n + COLS - 1) / COLS;
    if (rows > 3) {
        float track = pk::SCREEN_H - 240 - 140;
        float hh = std::max(40.0f, track * 3 / rows);
        float yy = 240 + (track - hh) * (a.scroll[a.tab] / std::max(1, rows - 2));
        gfx::rounded_rect(pk::SCREEN_W - 44, 240, 6, track, 3, rgb(0xffffff, 0.12f));
        gfx::rounded_rect(pk::SCREEN_W - 44, yy, 6, hh, 3, rgb(0xffffff, 0.6f));
    }
}

void flow_card(App &a, const Game &g, float cx, float cy, float w, float ang, float z, float alpha, bool urgent) {
    const float focal = 1400, hw = w / 2, hh = w / 2;
    float ca = std::cos(ang), sa = std::sin(ang);
    float xl = -hw * ca, zl = z - hw * sa, xr = hw * ca, zr = z + hw * sa;
    auto proj = [&](float x, float y, float zz) {
        float s = focal / (focal + zz);
        return gfx::Point{cx + x * s, cy + y * s, 1.0f / s};
    };
    gfx::Point q[4] = {proj(xl, -hh, zl), proj(xr, -hh, zr), proj(xr, hh, zr), proj(xl, hh, zl)};
    const Pic *img = urgent ? picture(a, g.icon, 512, false) : nullptr;
    float ia = img ? img->alpha(a.t) : 0;
    if (ia < 1) {
        gfx::solid_quad(q, rgb(0x16336a, alpha));
        if (std::fabs(ang) < 0.05f) {
            auto &f = theme::fonts();
            auto lines = font::wrap(f.bold, 34, g.name, w - 40, 4);
            float ly = cy - lines.size() * font::line_height(f.bold, 34) / 2;
            for (auto &l : lines) {
                font::draw(f.bold, 34, l, cx, ly, theme::TEXT.with_alpha(alpha * (1 - ia)), font::CENTER);
                ly += font::line_height(f.bold, 34);
            }
        }
    }
    if (img) gfx::image_quad(img->tex, q, alpha * ia);
    const float refl = 0.3f;
    gfx::Point r[4] = {q[3], q[2], proj(xr, hh + w * refl, zr), proj(xl, hh + w * refl, zl)};
    if (img) gfx::image_quad(img->tex, r, alpha * ia * 0.22f, 1.0f, 1.0f - refl);
    else gfx::solid_quad(r, rgb(0x16336a, alpha * 0.15f));
    gfx::vfade_quad(r, rgb(0x041838), 0.35f, 1.0f);
}

void draw_coverflow(App &a) {
    auto &f = theme::fonts();
    Tab &tb = a.tabs[a.tab];
    const Game *fg = focused_game(a);
    draw_backdrop(a, fg, 0.95f);
    const int n = (int)tb.games.size();
    a.flow[a.tab] = approach(a.flow[a.tab], (float)a.focus[a.tab], a.dt, 11);
    const float pos = a.flow[a.tab];
    const float cx = pk::SCREEN_W / 2, cy = 470, S = 440;
    std::vector<std::pair<float, int>> order;
    for (int i = std::max(0, (int)pos - 8); i <= std::min(n - 1, (int)pos + 9); i++) order.push_back({std::fabs(i - pos), i});
    std::sort(order.begin(), order.end(), [](auto &x, auto &y) { return x.first > y.first; });
    for (auto &o : order) {
        int i = o.second;
        float d = i - pos, ad = std::fabs(d), side = d < 0 ? -1.0f : 1.0f;
        float k = std::min(1.0f, ad);
        float ang = side * 1.05f * k;
        float x = side * (k * 360 + std::max(0.0f, ad - 1) * 160);
        float z = k * 420;
        float alpha = ad > 6 ? std::max(0.0f, 7 - ad) : 1.0f;
        flow_card(a, a.lib.games[tb.games[i]], cx + x, cy, S, ang, z, alpha, ad < 5);
    }
    if (fg) {
        bool settled = std::fabs(pos - a.focus[a.tab]) < 0.05f;
        if (settled && !a.dialog.open) theme::focus_frame(cx - S / 2, cy - S / 2, S, S, 6, a.t);
        if (settled && is_locked(a, *fg)) lock_badge(cx + S / 2 - 62, cy - S / 2 + 12, 50);
        float y = cy + S / 2 + 60;
        font::draw(f.bold, 46, font::ellipsize(f.bold, 46, fg->name, 1400), cx, y, theme::TEXT, font::CENTER);
        y += 64;
        std::string m = fg->id;
        if (is_locked(a, *fg)) m += "   ·   mit PIN gesperrt";
        font::draw(f.regular, 28, m, cx, y, theme::TEXT_DIM, font::CENTER);
    }
    if (n > 1) {
        std::string c = std::to_string(a.focus[a.tab] + 1) + " / " + std::to_string(n);
        font::draw(f.regular, 24, c, cx, 168, theme::TEXT_FAINT, font::CENTER);
    }
}

void draw(App &a) {
    gfx::begin(theme::BG_BOTTOM);
    theme::background(a.t);
    if (!a.loaded) {
        theme::center_message("Spiele werden eingelesen …", "", true, a.t);
    } else if (a.tabs.empty() || a.tabs[a.tab].games.empty()) {
        draw_tabs(a);
        theme::center_message("Keine Spiele gefunden",
                              a.lib.note.empty() ? "Installierte Titel erscheinen hier automatisch." : a.lib.note);
    } else {
        if (a.coverflow) draw_coverflow(a);
        else draw_grid(a);
        draw_tabs(a);
        if (!a.dialog.open)
            theme::hints({{"x", "Starten"},
                          {"t", a.coverflow ? "Raster" : "Coverflow"},
                          {"L1", ""},
                          {"R1", "Ordner"},
                          {"opt", "Optionen"}});
    }
    if (a.t < a.toast_until) {
        auto &f = theme::fonts();
        float w = font::width(f.regular, 30, a.toast) + 80;
        gfx::rounded_rect((pk::SCREEN_W - w) / 2, pk::SCREEN_H - 250, w, 70, 35, rgb(0x0b1c3a, 0.94f));
        font::draw(f.regular, 30, a.toast, pk::SCREEN_W / 2, pk::SCREEN_H - 233, theme::TEXT, font::CENTER);
    }
    if (a.dialog.open) theme::dialog(a.dialog.title, a.dialog.text, a.dialog.buttons, a.dialog.focus, a.t);
    gfx::end();
}

// --- Eingabe ------------------------------------------------------------------------------

void handle_input(App &a) {
    pk::Input &in = a.input;
    if (a.dialog.open) {
        Dialog &d = a.dialog;
        int nb = (int)d.buttons.size();
        if (in.repeat(pk::BTN_LEFT) && d.focus > 0) d.focus--;
        if (in.repeat(pk::BTN_RIGHT) && d.focus < nb - 1) d.focus++;
        int result = -2;
        if (in.pressed(pk::BTN_CROSS)) result = d.focus;
        if (in.pressed(pk::BTN_CIRCLE)) result = -1;
        if (result != -2) {
            auto done = d.done;
            d.open = false;
            if (done) done(result);
        }
        return;
    }
    if (in.pressed(pk::BTN_OPTIONS) || in.pressed(pk::BTN_CIRCLE)) {
        show_dialog(a, "HiStart", "", {"Neu einlesen", "Beenden", "Abbrechen"}, [](int b) {
            if (b == 0) load_library(*g_app);
            if (b == 1) g_app->quit = true;
        });
        return;
    }
    if (!a.loaded || a.tabs.empty()) return;
    if (in.pressed(pk::BTN_L1) || in.pressed(pk::BTN_R1)) {
        int nt = (int)a.tabs.size();
        a.tab = (a.tab + (in.pressed(pk::BTN_R1) ? 1 : nt - 1)) % nt;
        return;
    }
    int n = (int)a.tabs[a.tab].games.size();
    int &fc = a.focus[a.tab];
    if (n == 0) return;
    if (a.coverflow) {
        if (in.repeat(pk::BTN_LEFT) && fc > 0) fc--;
        if (in.repeat(pk::BTN_RIGHT) && fc < n - 1) fc++;
        if (in.repeat(pk::BTN_UP)) fc = std::max(0, fc - 10);
        if (in.repeat(pk::BTN_DOWN)) fc = std::min(n - 1, fc + 10);
    } else {
        if (in.repeat(pk::BTN_LEFT) && fc % COLS > 0) fc--;
        if (in.repeat(pk::BTN_RIGHT) && fc % COLS < COLS - 1 && fc < n - 1) fc++;
        if (in.repeat(pk::BTN_UP) && fc >= COLS) fc -= COLS;
        if (in.repeat(pk::BTN_DOWN) && fc / COLS < (n - 1) / COLS) fc = std::min(n - 1, fc + COLS);
    }
    if (in.pressed(pk::BTN_TRIANGLE)) {
        a.coverflow = !a.coverflow;
        a.flow[a.tab] = (float)fc;
        save_config(a);
    }
    if (in.pressed(pk::BTN_CROSS))
        if (const Game *g = focused_game(a)) start_game(a, *g);
}

}  // namespace

int main() {
    pk::AppInfo info{"HiStart", "/data/histart"};
    if (!pk::init(info)) return 1;
    if (!gfx::init()) return 1;
    theme::Fonts fonts;
    theme::load(fonts);
    pk::jailbreak();  // für app.db und /user/appmeta

    static App app;
    g_app = &app;
    App &a = app;
    a.t = pk::now();
    a.pool = new jobs::Pool(2, 512 * 1024);
    load_config(a);
    load_library(a);

    while (!pk::should_quit() && !a.quit) {
        double now = pk::now();
        a.dt = (float)std::min(0.1, now - a.t);
        a.t = now;
        a.input.update(pk::poll(), now);
        handle_input(a);
        jobs::run_main();
        trim_pictures(a);
        draw(a);
        pk::present();
    }
    pk::shutdown();
    return 0;
}
