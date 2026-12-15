// HiFlix - Filme und Serien aus HiDrive auf der PS4.
//
// Bibliothek wie in PigFlix (/Pigflix/Filme, /Pigflix/Serien), Metadaten von
// TMDB, Raster- und Coverflow-Ansicht im Stil der PS4-Oberfläche.

#include "images.h"
#include "library.h"
#include "player.h"
#include "titles.h"

#include "font.h"
#include "gfx.h"
#include "http.h"
#include "input.h"
#include "jobs.h"
#include "pk.h"
#include "theme.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <unistd.h>
#include <memory>
#include <string>
#include <vector>

using gfx::rgb;
using pk::approach;

namespace {

enum Screen { HOME, DETAIL, SERIES, PLAYER, SETTINGS, PERSON };
enum Tab { TAB_HOME, TAB_MOVIES, TAB_SERIES, TAB_COUNT };
const char *TAB_NAMES[TAB_COUNT] = {"Start", "Filme", "Serien"};
enum Sort { SORT_NEW, SORT_AZ, SORT_YEAR, SORT_RATING, SORT_COUNT };
const char *SORT_NAMES[SORT_COUNT] = {"Neu hinzugefügt", "A-Z", "Jahr", "Bewertung"};

// Raster
constexpr int COLS = 7;
constexpr float TILE_W = 212, TILE_H = 318, GAP_X = 34, GAP_Y = 92;
constexpr float GRID_X = (pk::SCREEN_W - (COLS * TILE_W + (COLS - 1) * GAP_X)) / 2;
constexpr float GRID_Y = 250;

struct Dialog {
    bool open = false;
    std::string title, text;
    std::vector<std::string> buttons;
    int focus = 0;
    std::function<void(int)> done;
};

struct Menu {  // Auswahlliste (Tonspur, Untertitel, Sortierung)
    bool open = false;
    std::string title;
    std::vector<std::string> items;
    int focus = 0, checked = -1;
    std::function<void(int)> done;
};

struct App {
    Library lib;
    pk::Input input;
    double t = 0, dt = 0;
    Screen screen = HOME;
    Tab tab = TAB_HOME;
    Sort sort = SORT_NEW;
    std::string filter;  // Suche
    bool coverflow = false;

    // Startseite
    int focus[TAB_COUNT] = {};
    float scroll[TAB_COUNT] = {};  // Raster: Zeile (gleitend)
    float flow[TAB_COUNT] = {};    // Coverflow: Position (gleitend)

    // Startseite: Reihen
    struct StartEntry {
        const Item *item = nullptr;
        std::string video;  // gesetzt = Weiterschauen
        std::string key;    // Pfad + Video: Auswahl über Neuaufbau hinweg merken
    };
    struct StartRow {
        std::string title;
        bool wide = false;  // Querformat-Karten
        std::vector<StartEntry> e;
        int focus = 0;
        float scroll = 0;
    };
    std::vector<StartRow> rows;
    std::string rows_key;
    int row_focus = 0;
    float rows_scroll = 0;
    float tab_x = 0;                   // Unterstreichung
    std::vector<int> visible;          // Indizes in movies/series nach Filter+Sortierung
    std::string visible_key;
    double backdrop_since = 0;
    std::string backdrop_url, backdrop_prev;

    // Details
    Item current;
    int detail_focus = 0;
    bool in_cast = false;  // Detailseite: Fokus in der Besetzung
    bool cast_shown = false;  // untere Reihe hat Platz
    int lower_tab = 0;        // Filmseite unten: 0 Besetzung, 1 Ähnliche Titel
    int series_extra = 0;     // Serienseite: 0 Folgen, 1 Besetzung, 2 Ähnliche Titel
    std::vector<Item> similar;
    bool similar_loading = false;
    int sim_focus = 0;
    float sim_scroll = 0;
    std::vector<Item> history;  // für ○: zurück zum vorigen Titel
    int cast_focus = 0;
    float cast_scroll = 0;

    // Personenseite
    struct {
        int id = 0;
        PersonInfo info;
        bool loading = false, ok = false;
        std::vector<Item> items;  // Titel aus der eigenen Bibliothek
        int focus = 0;
        float scroll = 0;
    } person;
    Details det;          // Zusatzinfos von TMDB
    bool det_ok = false;
    std::string det_for;  // Pfad, zu dem det gehört

    // Zuordnung ändern
    struct Fix {
        bool open = false, loading = false;
        std::string query, error;
        std::vector<SearchHit> hits;
        int focus = 0;
        float scroll = 0;
    } fix;
    std::vector<Season> seasons;
    bool seasons_loading = false;
    std::string seasons_error;
    int season_focus = 0, episode_focus = 0;
    float episode_scroll = 0;
    float pill_scroll = 0;
    bool in_episodes = false;

    // Player
    Player player;
    std::string play_path, play_title, play_subtitle;
    Screen play_return = HOME;
    double osd_until = 0;
    double seek_target = -1, seek_last_input = 0;
    int seek_dir = 0;
    double last_progress_save = 0;
    bool stats = false;
    int next_episode = -1;  // automatisch weiter

    // Einstellungen
    int setting_focus = 0;
    bool checking = false;

    Dialog dialog;
    Menu menu;
    std::string toast;
    double toast_until = 0;
};

App *g_app = nullptr;

// Tastenhinweise der Seite - nicht, solange ein Menü oder Dialog darüber liegt
void hints(const std::vector<std::pair<std::string, std::string>> &items);

void hints(const std::vector<std::pair<std::string, std::string>> &items) {
    if (g_app && (g_app->menu.open || g_app->dialog.open)) return;
    theme::hints(items);
}

// --- Hilfen ---------------------------------------------------------------------------

std::vector<Item> &list(App &a) { return a.tab == TAB_SERIES ? a.lib.series : a.lib.movies; }

void show_toast(App &a, const std::string &text, double secs = 3.5) {
    a.toast = text;
    a.toast_until = a.t + secs;
}

void show_dialog(App &a, const std::string &title, const std::string &text, std::vector<std::string> buttons,
                 std::function<void(int)> done = nullptr) {
    a.dialog = Dialog{true, title, text, std::move(buttons), 0, std::move(done)};
}

void show_menu(App &a, const std::string &title, std::vector<std::string> items, int checked,
               std::function<void(int)> done) {
    a.menu = Menu{true, title, std::move(items), std::max(0, checked), checked, std::move(done)};
}

std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

void rebuild_visible(App &a) {
    auto &items = list(a);
    std::string key = std::to_string(a.tab) + "|" + std::to_string(a.sort) + "|" + a.filter + "|" +
                      std::to_string(items.size()) + "|" + std::to_string((uintptr_t)items.data());
    // Metadaten ändern sich laufend (Jahr/Bewertung): bei diesen Sortierungen
    // jede Sekunde neu sortieren, sonst nur bei Änderung.
    if (key == a.visible_key && !((a.sort == SORT_YEAR || a.sort == SORT_RATING) && fmod(a.t, 1.0) < a.dt)) return;
    std::string sel = a.visible.empty() || a.focus[a.tab] >= (int)a.visible.size()
                          ? ""
                          : (a.visible_key.empty() ? "" : items[std::min((size_t)a.visible[a.focus[a.tab]], items.size() - 1)].path);
    a.visible_key = key;
    a.visible.clear();
    std::string f = lower(a.filter);
    for (size_t i = 0; i < items.size(); i++)
        if (f.empty() || lower(items[i].title()).find(f) != std::string::npos) a.visible.push_back((int)i);
    std::stable_sort(a.visible.begin(), a.visible.end(), [&](int x, int y) {
        const Item &p = items[x], &q = items[y];
        switch (a.sort) {
        case SORT_NEW: return p.modified > q.modified;
        case SORT_AZ: return strcasecmp(p.title().c_str(), q.title().c_str()) < 0;
        case SORT_YEAR: return p.year > q.year;
        case SORT_RATING: return p.rating > q.rating;
        default: return false;
        }
    });
    int nf = 0;
    for (size_t i = 0; i < a.visible.size(); i++)
        if (items[a.visible[i]].path == sel) nf = (int)i;
    a.focus[a.tab] = std::min(nf, std::max(0, (int)a.visible.size() - 1));
}

const Item *focused_item(App &a) {
    if (a.visible.empty()) return nullptr;
    return &list(a)[a.visible[std::min(a.focus[a.tab], (int)a.visible.size() - 1)]];
}

std::string meta_line(const Item &it) {
    std::string s;
    auto add = [&](const std::string &x) {
        if (x.empty()) return;
        if (!s.empty()) s += "   ·   ";
        s += x;
    };
    add(it.year);
    if (it.rating > 0) {
        char b[16];
        snprintf(b, sizeof b, "★ %.1f", it.rating);
        add(b);
    }
    add(it.genres);
    if (!it.series && it.video_size > 0) add(titles::size_text(it.video_size));
    return s;
}

// Poster mit Platzhalter (Titel auf Farbfläche), wenn kein Bild da ist.
void draw_poster(const Item &it, float x, float y, float w, float h, float alpha, bool urgent) {
    const images::Image *img = images::get(images::tmdb(it.poster, "w342"), 342, urgent);
    float a = img ? img->alpha(g_app->t) : 0;
    if (a < 1) {
        gfx::rounded_rect(x, y, w, h, 6, rgb(0x16336a, 0.95f * alpha));
        gfx::vfade(x, y + h * 0.4f, w, h * 0.6f, rgb(0x061430), 0, 0.6f * alpha);
        auto &f = theme::fonts();
        float px = std::max(18.0f, w * 0.1f);
        auto lines = font::wrap(f.bold, px, it.title(), w - 24, 4);
        float ly = y + h * 0.5f - lines.size() * font::line_height(f.bold, px) / 2;
        for (auto &l : lines) {
            font::draw(f.bold, px, l, x + w / 2, ly, theme::TEXT.with_alpha(alpha * (1 - a)), font::CENTER);
            ly += font::line_height(f.bold, px);
        }
    }
    if (img) gfx::image_cover(img->tex, x, y, w, h, a * alpha);
}

void progress_bar(float x, float y, float w, float frac, float alpha) {
    gfx::rect(x, y, w, 6, rgb(0x000000, 0.55f * alpha));
    gfx::rect(x, y, w * std::max(0.0f, std::min(1.0f, frac)), 6, theme::ACCENT.with_alpha(alpha));
}

// Fortschritt eines Eintrags (Film: Datei; Serie: zuletzt gesehene Folge)
const Progress *item_progress(App &a, const Item &it) {
    if (!it.series) return a.lib.progress_for(it.video);
    const Progress *best = nullptr;
    for (auto &kv : a.lib.progress)
        if (kv.first.rfind(it.path + "/", 0) == 0 && (!best || kv.second.at > best->at)) best = &kv.second;
    return best;
}

// --- Hintergrund ---------------------------------------------------------------------

void draw_backdrop(App &a, const std::string &url, float strength) {
    if (url != a.backdrop_url) {
        a.backdrop_prev = a.backdrop_url;
        a.backdrop_url = url;
        a.backdrop_since = a.t;
    }
    auto draw_one = [&](const std::string &u, float alpha) {
        if (u.empty() || alpha <= 0.01f) return false;
        const images::Image *img = images::get(u, 1280, true);
        if (!img) return false;
        gfx::image_cover(img->tex, 0, 0, pk::SCREEN_W, pk::SCREEN_H, alpha * img->alpha(a.t) * strength);
        return true;
    };
    float k = (float)std::min(1.0, (a.t - a.backdrop_since) / 0.6);
    // altes Bild nur ausblenden, wenn das neue schon geladen ist
    const images::Image *cur = a.backdrop_url.empty() ? nullptr : images::get(a.backdrop_url, 1280, true);
    if (!cur) {
        draw_one(a.backdrop_prev, 1);
        a.backdrop_since = a.t;
    } else {
        draw_one(a.backdrop_prev, 1 - k);
        draw_one(a.backdrop_url, k);
    }
    // Lesbarkeit: abdunkeln wie in der PS4-Spieleansicht
    gfx::hfade(0, 0, pk::SCREEN_W * 0.75f, pk::SCREEN_H, rgb(0x041838), 0.92f * strength, 0.25f * strength);
    gfx::rect(pk::SCREEN_W * 0.75f, 0, pk::SCREEN_W * 0.25f, pk::SCREEN_H, rgb(0x041838, 0.25f * strength));
    gfx::vfade(0, pk::SCREEN_H * 0.45f, pk::SCREEN_W, pk::SCREEN_H * 0.55f, rgb(0x041838), 0, 0.95f * strength);
    gfx::vfade(0, 0, pk::SCREEN_W, 220, rgb(0x041838), 0.7f * strength, 0);
}

// --- Startseite: Kopf ------------------------------------------------------------------

void draw_tabs(App &a) {
    auto &f = theme::fonts();
    float x = 96;
    float target_x = 0, target_w = 0;
    for (int i = 0; i < TAB_COUNT; i++) {
        float w = font::width(f.bold, 40, TAB_NAMES[i]);
        bool on = i == a.tab;
        font::draw(on ? f.bold : f.regular, 40, TAB_NAMES[i], x, 56, on ? theme::TEXT : theme::TEXT_FAINT);
        if (on) {
            target_x = x;
            target_w = w;
        }
        x += w + 56;
    }
    if (a.tab_x == 0) a.tab_x = target_x;
    a.tab_x = approach(a.tab_x, target_x, a.dt, 16);
    gfx::rounded_rect(a.tab_x, 114, target_w, 4, 2, theme::TEXT);
    // Kontext rechts: Anzahl, Sortierung, Suche, Uhr
    std::string ctx = a.tab == TAB_HOME ? std::to_string(a.lib.movies.size()) + " Filme  ·  " +
                                              std::to_string(a.lib.series.size()) + " Serien"
                                        : std::to_string(a.visible.size()) + (a.tab == TAB_MOVIES ? " Filme" : " Serien");
    if (!a.filter.empty() && a.tab != TAB_HOME) ctx = "Suche \"" + a.filter + "\":  " + ctx;
    if (a.tab != TAB_HOME) ctx += "   ·   " + std::string(SORT_NAMES[a.sort]);
    if (a.lib.scanning) ctx = "Aktualisiere …   ·   " + ctx;
    time_t now = (time_t)pk::unix_time();
    struct tm lt;
    localtime_r(&now, &lt);
    char clock[16];
    strftime(clock, sizeof clock, "%H:%M", &lt);
    float cw = font::width(f.regular, 34, clock);
    font::draw(f.regular, 34, clock, pk::SCREEN_W - 96, 58, theme::TEXT, font::RIGHT);
    font::draw(f.regular, 28, ctx, pk::SCREEN_W - 96 - cw - 48, 64, theme::TEXT_DIM, font::RIGHT);
    if (a.lib.scanning) theme::spinner(pk::SCREEN_W - 96 - cw - 48 - font::width(f.regular, 28, ctx) - 30, 82, 13, a.t, theme::TEXT_DIM);
}

// --- Rasteransicht ----------------------------------------------------------------------

void draw_grid(App &a) {
    auto &items = list(a);
    auto &f = theme::fonts();
    const Item *fi = focused_item(a);
    draw_backdrop(a, fi ? images::tmdb(fi->backdrop, "w1280") : "", 0.55f);
    const int n = (int)a.visible.size();
    const int row = a.focus[a.tab] / COLS;
    // Fokuszeile bleibt in der oberen Hälfte
    float target = std::max(0, row - 1);
    a.scroll[a.tab] = approach(a.scroll[a.tab], target, a.dt, 12);
    const float row_h = TILE_H + GAP_Y;
    const float base_y = GRID_Y - a.scroll[a.tab] * row_h;
    gfx::clip_push(0, 150, pk::SCREEN_W, pk::SCREEN_H - 150);
    int first_row = std::max(0, (int)a.scroll[a.tab] - 1), last_row = (int)a.scroll[a.tab] + 4;
    // Vorladen: nächste zwei Zeilen mit geringer Priorität
    for (int i = first_row * COLS; i < std::min(n, (last_row + 2) * COLS); i++) {
        int r = i / COLS, c = i % COLS;
        const Item &it = items[a.visible[i]];
        if (r > last_row) {
            images::get(images::tmdb(it.poster, "w342"), 342, false);
            continue;
        }
        float x = GRID_X + c * (TILE_W + GAP_X), y = base_y + r * row_h;
        if (y > pk::SCREEN_H || y + TILE_H < 150) continue;
        bool focus = i == a.focus[a.tab];
        float s = focus ? 1.08f : 1.0f;
        float w = TILE_W * s, h = TILE_H * s;
        float px = x - (w - TILE_W) / 2, py = y - (h - TILE_H) / 2;
        if (focus) gfx::rounded_rect(px + 6, py + 14, w, h, 8, rgb(0, 0.45f));  // Schatten
        draw_poster(it, px, py, w, h, focus ? 1.0f : 0.86f, true);
        const Progress *p = item_progress(a, it);
        if (p && p->watched() && !it.series) {
            gfx::rounded_rect(px + w - 48, py + 10, 38, 38, 19, rgb(0x0c2a5c, 0.9f));
            font::draw(f.bold, 24, "✓", px + w - 29, py + 14, theme::TEXT, font::CENTER);
        } else if (p && p->pos > 60) {
            progress_bar(px + 10, py + h - 16, w - 20, p->fraction(), 1);
        }
        if (focus) {
            theme::focus_frame(px, py, w, h, 6, a.t);
            std::string t = font::ellipsize(f.bold, 28, it.title(), TILE_W + GAP_X * 2 - 10);
            font::draw(f.bold, 28, t, x + TILE_W / 2, py + h + 16, theme::TEXT, font::CENTER);
            if (!it.year.empty())
                font::draw(f.regular, 24, it.year, x + TILE_W / 2, py + h + 52, theme::TEXT_DIM, font::CENTER);
        }
    }
    gfx::clip_pop();
    // Bildlaufleiste
    int rows = (n + COLS - 1) / COLS;
    if (rows > 3) {
        float track = pk::SCREEN_H - 250 - 140;
        float hh = std::max(40.0f, track * 3 / rows);
        float yy = 250 + (track - hh) * (a.scroll[a.tab] / std::max(1, rows - 2));
        gfx::rounded_rect(pk::SCREEN_W - 44, 250, 6, track, 3, rgb(0xffffff, 0.12f));
        gfx::rounded_rect(pk::SCREEN_W - 44, yy, 6, hh, 3, rgb(0xffffff, 0.6f));
    }
}

// --- Coverflow ---------------------------------------------------------------------------

// Eine Karte im Raum: Mitte cx, Winkel ang (Bogenmaß, um die senkrechte Achse),
// Tiefe z (> 0 = hinten). Projiziert auf den Bildschirm.
void flow_card(const Item &it, float cx, float cy, float w, float h, float ang, float z, float alpha, bool urgent) {
    const float focal = 1400;
    const float hw = w / 2, hh = h / 2;
    float ca = std::cos(ang), sa = std::sin(ang);
    // Ecken im Raum (x links/rechts, z Tiefe)
    float xl = -hw * ca, zl = z - hw * sa;
    float xr = hw * ca, zr = z + hw * sa;
    auto proj = [&](float x, float y, float zz) {
        float s = focal / (focal + zz);
        return gfx::Point{cx + x * s, cy + y * s, 1.0f / s};
    };
    gfx::Point q[4] = {proj(xl, -hh, zl), proj(xr, -hh, zr), proj(xr, hh, zr), proj(xl, hh, zl)};
    const images::Image *img = images::get(images::tmdb(it.poster, "w342"), 342, urgent);
    float ia = img ? img->alpha(g_app->t) : 0;
    if (ia < 1) {
        gfx::solid_quad(q, rgb(0x16336a, alpha));
        if (std::fabs(ang) < 0.05f) {  // Titel nur auf der flachen Mittelkarte
            auto &f = theme::fonts();
            auto lines = font::wrap(f.bold, 34, it.title(), w - 40, 4);
            float ly = cy - lines.size() * font::line_height(f.bold, 34) / 2;
            for (auto &l : lines) {
                font::draw(f.bold, 34, l, cx, ly, theme::TEXT.with_alpha(alpha * (1 - ia)), font::CENTER);
                ly += font::line_height(f.bold, 34);
            }
        }
    }
    if (img) gfx::image_quad(img->tex, q, alpha * ia);
    // Spiegelung: unten angesetzt, gespiegelt, ausgeblendet
    const float refl = 0.32f;
    gfx::Point r[4] = {q[3], q[2], proj(xr, hh + h * refl, zr), proj(xl, hh + h * refl, zl)};
    if (img) gfx::image_quad(img->tex, r, alpha * ia * 0.22f, 1.0f, 1.0f - refl);
    else gfx::solid_quad(r, rgb(0x16336a, alpha * 0.15f));
    gfx::vfade_quad(r, rgb(0x041838), 0.35f, 1.0f);
}

void draw_coverflow(App &a) {
    auto &items = list(a);
    auto &f = theme::fonts();
    const Item *fi = focused_item(a);
    draw_backdrop(a, fi ? images::tmdb(fi->backdrop, "w1280") : "", 0.9f);
    const int n = (int)a.visible.size();
    a.flow[a.tab] = approach(a.flow[a.tab], (float)a.focus[a.tab], a.dt, 11);
    const float pos = a.flow[a.tab];
    const float cx = pk::SCREEN_W / 2, cy = 470;
    const float W = 330, H = 495;
    // Reihenfolge: von außen nach innen zeichnen (Mitte zuletzt)
    std::vector<std::pair<float, int>> order;
    for (int i = std::max(0, (int)pos - 8); i <= std::min(n - 1, (int)pos + 9); i++) order.push_back({std::fabs(i - pos), i});
    std::sort(order.begin(), order.end(), [](auto &x, auto &y) { return x.first > y.first; });
    for (auto &o : order) {
        int i = o.second;
        float d = i - pos;  // Abstand zur Mitte (gleitend)
        float ad = std::fabs(d);
        float side = d < 0 ? -1.0f : 1.0f;
        float k = std::min(1.0f, ad);  // 0 = Mitte, 1 = Seite
        float ang = side * 1.05f * k;  // ~60°
        float x = side * (k * 300 + std::max(0.0f, ad - 1) * 150);
        float z = k * 380;
        float alpha = ad > 6 ? std::max(0.0f, 7 - ad) : 1.0f;
        flow_card(items[a.visible[i]], cx + x, cy, W, H, ang, z, alpha, ad < 4);
    }
    if (fi) {
        // Fokusrahmen um die Mittelkarte, sobald sie steht
        if (std::fabs(pos - a.focus[a.tab]) < 0.05f) theme::focus_frame(cx - W / 2, cy - H / 2, W, H, 4, a.t);
        float y = cy + H / 2 + 52;
        font::draw(f.bold, 46, font::ellipsize(f.bold, 46, fi->title(), 1400), cx, y, theme::TEXT, font::CENTER);
        y += 66;
        std::string m = meta_line(*fi);
        if (!m.empty()) font::draw(f.regular, 28, m, cx, y, theme::TEXT_DIM, font::CENTER);
        y += 48;
        if (!fi->overview.empty()) {
            auto lines = font::wrap(f.regular, 26, fi->overview, 1240, 2);
            for (auto &l : lines) {
                font::draw(f.regular, 26, l, cx, y, theme::TEXT_FAINT, font::CENTER);
                y += 36;
            }
        }
        const Progress *p = item_progress(a, *fi);
        if (p && p->pos > 60 && !p->watched()) progress_bar(cx - W / 2 + 12, cy + H / 2 - 18, W - 24, p->fraction(), 1);
    }
    // Position
    if (n > 1) {
        std::string c = std::to_string(a.focus[a.tab] + 1) + " / " + std::to_string(n);
        font::draw(f.regular, 24, c, cx, 168, theme::TEXT_FAINT, font::CENTER);
    }
}

// --- Detailseite (Film) ---------------------------------------------------------------

struct Button {
    std::string label;
    std::function<void()> action;
};

void start_playback(App &a, const std::string &path, const std::string &title, const std::string &subtitle,
                    double from, Screen back);

void open_fix(App &a);

std::vector<Button> movie_buttons(App &a) {
    std::vector<Button> b;
    const Item &it = a.current;
    const Progress *p = a.lib.progress_for(it.video);
    if (p && p->pos > 60 && !p->watched()) {
        double pos = p->pos;
        b.push_back({"Fortsetzen (" + titles::clock_text(pos) + ")",
                     [&a, pos]() { start_playback(a, a.current.video, a.current.title(), a.current.year, pos, DETAIL); }});
        b.push_back({"Von vorn", [&a]() { start_playback(a, a.current.video, a.current.title(), a.current.year, 0, DETAIL); }});
    } else {
        b.push_back({"Abspielen", [&a]() { start_playback(a, a.current.video, a.current.title(), a.current.year, 0, DETAIL); }});
    }
    if (p && p->watched())
        b.push_back({"Ungesehen", [&a]() {
                         a.lib.progress.erase(a.current.video);
                         a.lib.save_progress();
                     }});
    else
        b.push_back({"Gesehen", [&a]() { a.lib.set_progress(a.current.video, 1, 1); }});
    b.push_back({"Zuordnung ändern", [&a]() { open_fix(a); }});
    return b;
}

// Zusatzinfos zum aktuellen Eintrag anfordern
std::vector<std::string> split_genres(const std::string &g) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p < g.size()) {
        size_t q = g.find(", ", p);
        if (q == std::string::npos) q = g.size();
        if (q > p) out.push_back(g.substr(p, q - p));
        p = q + 2;
    }
    return out;
}

// TMDB-Empfehlungen auf die eigene Bibliothek abbilden, bei wenigen Treffern mit
// Titeln gleicher Genres auffüllen
std::vector<Item> match_related(App &a, const std::vector<std::pair<bool, int>> &ids) {
    std::vector<Item> out;
    auto have = [&](const Item &i) {
        if (i.path == a.current.path) return true;
        for (auto &o : out)
            if (o.path == i.path) return true;
        return false;
    };
    for (auto &id : ids) {
        if (out.size() >= 20) break;
        for (auto &i : id.first ? a.lib.series : a.lib.movies)
            if (i.tmdb_id == id.second && !have(i)) out.push_back(i);
    }
    auto mine = split_genres(a.current.genres);
    if (out.size() < 12 && !mine.empty()) {
        std::vector<std::pair<int, const Item *>> cand;
        for (auto &i : a.current.series ? a.lib.series : a.lib.movies) {
            if (have(i)) continue;
            int score = 0;
            for (auto &g : split_genres(i.genres))
                for (auto &m : mine)
                    if (g == m) score++;
            // mindestens die Hälfte der Genres gemeinsam
            if (score * 2 >= (int)mine.size() && score > 0) cand.push_back({score, &i});
        }
        std::stable_sort(cand.begin(), cand.end(), [](auto &x, auto &y) {
            return x.first != y.first ? x.first > y.first : x.second->rating > y.second->rating;
        });
        for (auto &c : cand) {
            if (out.size() >= 16) break;
            out.push_back(*c.second);
        }
    }
    return out;
}

void request_details(App &a) {
    a.det = Details{};
    a.det_ok = false;
    a.det_for = a.current.path;
    std::string path = a.current.path;
    a.lib.details(a.current, [&a, path](const Details &d, bool ok) {
        if (a.current.path != path) return;
        a.det = d;
        a.det_ok = ok;
    });
    a.similar.clear();
    a.similar_loading = true;
    a.sim_focus = 0;
    a.sim_scroll = 0;
    a.lib.related(a.current, [&a, path](std::vector<std::pair<bool, int>> ids) {
        if (a.current.path != path) return;
        a.similar_loading = false;
        a.similar = match_related(a, ids);
    });
}

// Altersfreigabe als farbiges Schild (Farben wie die FSK-Kennzeichen)
float fsk_badge(const std::string &cert, float x, float y) {
    if (cert.empty()) return 0;
    auto &f = theme::fonts();
    int n = atoi(cert.c_str());
    uint32_t col = n >= 18 ? 0xe5322d : n >= 16 ? 0x1f8fd6 : n >= 12 ? 0x2da84a : n >= 6 ? 0xf6d21b : 0xffffff;
    std::string label = "FSK " + cert;
    float w = font::width(f.bold, 22, label) + 22;
    gfx::rounded_rect(x, y, w, 36, 6, rgb(col));
    font::draw(f.bold, 22, label, x + w / 2, y + 5, n >= 6 && n < 18 && n != 16 ? rgb(0x101010) : rgb(0xffffff),
               font::CENTER);
    return w;
}

// Infozeile mit Plaketten: Jahr · Laufzeit · FSK · ★ · Technik
float info_row(App &a, const Item &it, float x, float y, bool series) {
    auto &f = theme::fonts();
    float cx = x;
    auto text = [&](const std::string &t) {
        if (t.empty()) return;
        if (cx > x) {
            font::draw(f.regular, 28, "·", cx + 10, y + 2, theme::TEXT_FAINT);
            cx += 34;
        }
        cx += font::draw(f.regular, 28, t, cx, y + 2, theme::TEXT_DIM);
    };
    text(it.year);
    int rt = a.det.runtime > 0 ? a.det.runtime : it.runtime;
    if (series) {
        if (a.det.seasons > 0)
            text(std::to_string(a.det.seasons) + (a.det.seasons == 1 ? " Staffel" : " Staffeln"));
        if (!a.det.status.empty()) text(a.det.status);
    } else if (rt > 0) {
        text(titles::duration_text(rt * 60.0));
    }
    if (!a.det.certification.empty()) {
        cx += cx > x ? 20 : 0;
        cx += fsk_badge(a.det.certification, cx, y) + 4;
    }
    if (it.rating > 0) {
        char b[16];
        snprintf(b, sizeof b, "★ %.1f", it.rating);
        text(b);
    }
    return cx;
}

void tag_pills(const std::string &tags, float x, float y) {
    auto &f = theme::fonts();
    float tx = x;
    size_t s = 0;
    while (s < tags.size()) {  // "1080p · x265" -> einzelne Plaketten
        size_t e = tags.find(" · ", s);
        std::string tg = tags.substr(s, e == std::string::npos ? std::string::npos : e - s);
        float tw = font::width(f.bold, 20, tg) + 22;
        gfx::outline(tx, y, tw, 32, 6, 2, rgb(0xffffff, 0.45f));
        font::draw(f.bold, 20, tg, tx + tw / 2, y + 4, theme::TEXT_DIM, font::CENTER);
        tx += tw + 10;
        if (e == std::string::npos) break;
        s = e + 3;
    }
}

// Besetzung als Reihe kleiner Porträts
// Schrift hat keine Zeichen für CJK, Arabisch, Hebräisch usw. (wird zu "???")
bool drawable(const std::string &s) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        uint32_t cp = c;
        int len = 1;
        if (c >= 0xF0) cp = c & 7, len = 4;
        else if (c >= 0xE0) cp = c & 15, len = 3;
        else if (c >= 0xC0) cp = c & 31, len = 2;
        for (int k = 1; k < len && i + k < s.size(); k++) cp = (cp << 6) | (s[i + k] & 63);
        if ((cp >= 0x0590 && cp < 0x1E00) || cp >= 0x2E80) return false;
        i += len;
    }
    return true;
}

void cast_row(App &a, float x, float y, float max_w, bool focus) {
    if (a.det.cast.empty()) return;
    auto &f = theme::fonts();
    const float cw = 112, ch = 154, gap = 24;
    const int n = (int)a.det.cast.size(), vis = (int)((max_w + gap) / (cw + gap));
    a.cast_focus = std::min(a.cast_focus, n - 1);
    float target = std::max(0, std::min(a.cast_focus - vis + 2, n - vis));
    a.cast_scroll = approach(a.cast_scroll, target, a.dt, 14);
    gfx::clip_push(x - 20, y - 20, max_w + 40, ch + 100);
    for (int i = 0; i < n; i++) {
        const CastMember &m = a.det.cast[i];
        float cx = x + (i - a.cast_scroll) * (cw + gap);
        if (cx + cw < x - 20 || cx > x + max_w + 20) continue;
        bool on = focus && i == a.cast_focus && !a.fix.open;
        const images::Image *img = m.photo.empty() ? nullptr : images::get(images::tmdb(m.photo, "w185"), 185, false);
        float ia = img ? img->alpha(a.t) : 0;
        gfx::rounded_rect(cx, y, cw, ch, 10, rgb(0x16336a, 0.9f));
        if (ia < 1) {
            std::string ini;
            for (size_t k = 0; k < m.name.size(); k++)
                if (k == 0 || m.name[k - 1] == ' ') ini += m.name[k];
            font::draw(f.bold, 40, ini.substr(0, 2), cx + cw / 2, y + ch / 2 - 26, theme::TEXT_FAINT, font::CENTER);
        }
        if (img) {
            gfx::clip_push(cx, y, cw, ch);
            gfx::image_cover(img->tex, cx, y, cw, ch, ia * (focus && !on ? 0.75f : 1.0f));
            gfx::clip_pop();
        }
        if (on) theme::focus_frame(cx, y, cw, ch, 10, a.t);
        if (drawable(m.name))
            font::draw(f.bold, 20, font::ellipsize(f.bold, 20, m.name, cw + 16), cx + cw / 2, y + ch + 10,
                       on ? theme::TEXT : theme::TEXT_DIM, font::CENTER);
        font::draw(f.regular, 18, font::ellipsize(f.regular, 18, m.role, cw + 16), cx + cw / 2, y + ch + 38,
                   theme::TEXT_FAINT, font::CENTER);
    }
    gfx::clip_pop();
}

// Ähnliche Titel als Posterreihe
void similar_row(App &a, float x, float y, float max_w, float cw, bool focus) {
    auto &f = theme::fonts();
    const float ch = cw * 1.5f, gap = cw > 150 ? 24 : 20;
    const int n = (int)a.similar.size();
    if (n == 0) {
        if (a.similar_loading) theme::spinner(x + 30, y + 40, 20, a.t, theme::TEXT);
        else font::draw(f.regular, 26, "Keine ähnlichen Titel in deiner Bibliothek.", x, y + 20, theme::TEXT_DIM);
        return;
    }
    a.sim_focus = std::min(a.sim_focus, n - 1);
    const int vis = (int)((max_w + gap) / (cw + gap));
    float target = std::max(0, std::min(a.sim_focus - vis + 2, n - vis));
    a.sim_scroll = approach(a.sim_scroll, target, a.dt, 14);
    gfx::clip_push(x - 20, y - 20, max_w + 40, ch + 40);
    for (int i = 0; i < n; i++) {
        float cx = x + (i - a.sim_scroll) * (cw + gap);
        if (cx + cw < x - 20 || cx > x + max_w + 20) continue;
        bool on = focus && i == a.sim_focus && !a.fix.open;
        draw_poster(a.similar[i], cx, y, cw, ch, focus && !on ? 0.8f : 1.0f, true);
        if (on) theme::focus_frame(cx, y, cw, ch, 6, a.t);
    }
    gfx::clip_pop();
}

// Reiter über der unteren Reihe der Filmseite
void lower_tabs(App &a, float x, float y) {
    auto &f = theme::fonts();
    const char *names[2] = {"Besetzung", "Ähnliche Titel"};
    float cx = x;
    for (int i = 0; i < 2; i++) {
        if (i == 0 && a.det.cast.empty()) continue;
        bool on = a.lower_tab == i;
        cx += font::draw(f.bold, 26, names[i], cx, y, on ? theme::TEXT : theme::TEXT_FAINT) + 36;
    }
    if (!a.det.cast.empty()) font::draw(f.regular, 20, "L1 / R1", cx, y + 5, theme::TEXT_FAINT);
}

std::string date_text(const std::string &iso);
void open_item(App &a, const Item &it);

// Titel aus Empfehlung/Person öffnen; ○ führt zurück
void open_related(App &a, const Item &it) {
    a.history.push_back(a.current);
    if (a.history.size() > 20) a.history.erase(a.history.begin());
    open_item(a, it);
}

void go_back(App &a) {
    if (a.history.empty()) {
        a.screen = HOME;
        return;
    }
    Item prev = a.history.back();
    a.history.pop_back();
    open_item(a, prev);
}

// --- Personenseite ----------------------------------------------------------------------

void open_person(App &a, const CastMember &m) {
    if (m.id <= 0) {
        show_toast(a, "Keine Angaben zu " + m.name);
        return;
    }
    a.person = {};
    a.person.id = m.id;
    a.person.info.name = m.name;
    a.person.info.photo = m.photo;
    a.person.loading = true;
    a.screen = PERSON;
    int id = m.id;
    a.lib.person(id, [&a, id](const PersonInfo &p, bool ok) {
        if (a.person.id != id) return;
        a.person.loading = false;
        a.person.ok = ok;
        if (!ok) return;
        a.person.info = p;
        // Titel aus der eigenen Bibliothek, neueste zuerst, ohne Doppelte
        std::vector<Item> found;
        for (auto &c : p.credits)
            for (auto *list : {&a.lib.movies, &a.lib.series})
                for (auto &i : *list)
                    if (i.tmdb_id == c.second && i.series == c.first &&
                        std::none_of(found.begin(), found.end(), [&](const Item &x) { return x.path == i.path; }))
                        found.push_back(i);
        std::stable_sort(found.begin(), found.end(), [](const Item &x, const Item &y) { return x.year > y.year; });
        a.person.items = std::move(found);
    });
}

int age_years(const std::string &from, const std::string &to) {
    if (from.size() < 10) return -1;
    std::string t = to;
    if (t.size() < 10) {
        time_t now = time(nullptr);
        char buf[16];
        strftime(buf, sizeof buf, "%Y-%m-%d", localtime(&now));
        t = buf;
    }
    int y = atoi(t.c_str()) - atoi(from.c_str());
    if (t.substr(5, 5) < from.substr(5, 5)) y--;
    return y;
}

void draw_person(App &a) {
    auto &f = theme::fonts();
    const PersonInfo &p = a.person.info;
    gfx::rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, rgb(0x061634));
    // Hintergrund: Bild des gewählten Titels, stark abgedunkelt
    if (!a.person.items.empty())
        draw_backdrop(a, images::tmdb(a.person.items[std::min(a.person.focus, (int)a.person.items.size() - 1)].backdrop, "w1280"),
                      0.55f);
    const float px = 120, py = 110, pw = 300, ph = 450;
    gfx::rounded_rect(px + 8, py + 14, pw, ph, 14, rgb(0, 0.5f));
    gfx::rounded_rect(px, py, pw, ph, 14, rgb(0x16336a));
    const images::Image *img = p.photo.empty() ? nullptr : images::get(images::tmdb(p.photo, "h632"), 632, true);
    if (img) {
        gfx::clip_push(px, py, pw, ph);
        gfx::image_cover(img->tex, px, py, pw, ph, img->alpha(a.t));
        gfx::clip_pop();
    }
    const float x = px + pw + 60, w = pk::SCREEN_W - x - 120;
    float y = py + 4;
    font::draw(f.bold, 60, font::ellipsize(f.bold, 60, p.name, w), x, y, theme::TEXT);
    y += 82;
    std::string line = p.known_for;
    if (p.birthday.size() >= 10) {
        line += (line.empty() ? "" : "   ·   ") + std::string("geboren ") + date_text(p.birthday);
        if (p.deathday.empty()) {
            int age = age_years(p.birthday, "");
            if (age > 0) line += " (" + std::to_string(age) + ")";
        }
    }
    if (!p.place.empty()) line += " in " + p.place;
    if (p.deathday.size() >= 10) {
        line += "   ·   gestorben " + date_text(p.deathday);
        int age = age_years(p.birthday, p.deathday);
        if (age > 0) line += " (" + std::to_string(age) + ")";
    }
    if (!line.empty()) {
        font::draw(f.regular, 26, font::ellipsize(f.regular, 26, line, w), x, y, theme::TEXT_DIM);
        y += 54;
    }
    if (a.person.loading) theme::spinner(x + 30, y + 40, 22, a.t, theme::TEXT);
    else if (!a.person.ok) font::draw(f.regular, 26, "TMDB nicht erreichbar.", x, y, theme::TEXT_DIM);
    else if (!p.bio.empty()) font::draw_wrapped(f.regular, 25, p.bio, x, y, w, theme::TEXT, 10);
    else font::draw(f.regular, 26, "Keine Biografie vorhanden.", x, y, theme::TEXT_FAINT);

    // Titel aus der Bibliothek
    const float ry = 680;
    const int n = (int)a.person.items.size();
    std::string head = "In deiner Bibliothek";
    if (n > 0) head += "  ·  " + std::to_string(n);
    font::draw(f.bold, 30, head, px, ry - 52, theme::TEXT);
    if (!a.person.loading && n == 0)
        font::draw(f.regular, 26, "Keine weiteren Titel mit dieser Person gefunden.", px, ry + 10, theme::TEXT_DIM);
    const float cw = 190, ch = 285, gap = 24;
    int vis = (int)((pk::SCREEN_W - px) / (cw + gap));
    float target = std::max(0, std::min(a.person.focus - 2, n - vis + 1));
    a.person.scroll = approach(a.person.scroll, std::max(0.0f, target), a.dt, 14);
    for (int i = 0; i < n; i++) {
        float cx = px + (i - a.person.scroll) * (cw + gap);
        if (cx > pk::SCREEN_W || cx + cw < -40) continue;
        bool on = i == a.person.focus;
        float s = on ? 1.07f : 1.0f;
        float w2 = cw * s, h2 = ch * s, x2 = cx - (w2 - cw) / 2, y2 = ry - (h2 - ch) / 2;
        if (on) gfx::rounded_rect(x2 + 6, y2 + 12, w2, h2, 10, rgb(0, 0.45f));
        draw_poster(a.person.items[i], x2, y2, w2, h2, on ? 1.0f : 0.85f, true);
        if (on) theme::focus_frame(x2, y2, w2, h2, 6, a.t);
    }
    if (n > 0) hints({{"x", "Öffnen"}, {"o", "Zurück"}});
    else hints({{"o", "Zurück"}});
}

void person_input(App &a) {
    pk::Input &in = a.input;
    if (in.pressed(pk::BTN_CIRCLE)) {
        a.screen = a.current.series ? SERIES : DETAIL;
        return;
    }
    int n = (int)a.person.items.size();
    if (in.repeat(pk::BTN_LEFT) && a.person.focus > 0) a.person.focus--;
    if (in.repeat(pk::BTN_RIGHT) && a.person.focus < n - 1) a.person.focus++;
    if (in.pressed(pk::BTN_CROSS) && n > 0) open_related(a, a.person.items[a.person.focus]);
}

void draw_detail(App &a) {
    auto &f = theme::fonts();
    const Item &it = a.current;
    draw_backdrop(a, images::tmdb(it.backdrop, "w1280"), 1.0f);
    // Ohne Hintergrundbild: Poster rechts
    if (it.backdrop.empty()) {
        const float pw = 360, ph = 540, px = pk::SCREEN_W - 120 - pw, py = 190;
        gfx::rounded_rect(px + 8, py + 16, pw, ph, 8, rgb(0, 0.5f));
        draw_poster(it, px, py, pw, ph, 1, true);
    }
    const float x = 120, w = 1080;
    float y = 170;
    auto tl = font::wrap(f.bold, 66, it.title(), w, 2);
    for (auto &l : tl) {
        font::draw(f.bold, 66, l, x, y, theme::TEXT);
        y += 80;
    }
    if (!a.det.original_title.empty() && drawable(a.det.original_title)) {
        font::draw(f.regular, 26, "Originaltitel: " + a.det.original_title, x, y - 4, theme::TEXT_FAINT);
        y += 40;
    }
    y += 8;
    info_row(a, it, x, y, false);
    y += 54;
    std::string genres = !a.det.genres.empty() ? a.det.genres : it.genres;
    if (!genres.empty()) {
        font::draw(f.regular, 26, genres, x, y, theme::TEXT_DIM);
        y += 44;
    }
    std::string tags = titles::tags(it.video.substr(it.video.rfind('/') + 1));
    if (!tags.empty()) {
        tag_pills(tags, x, y);
        y += 52;
    }
    if (!a.det.tagline.empty()) {
        font::draw(f.bold, 28, "„" + a.det.tagline + "“", x, y + 4, theme::TEXT);
        y += 50;
    }
    // Platz für Schaltflächen und Besetzung lassen
    int ov_lines = std::max(2, std::min(4, (int)((600 - 60 - y) / 38)));
    if (!it.overview.empty())
        y += 6 + font::draw_wrapped(f.regular, 28, it.overview, x, y + 6, w, theme::TEXT, ov_lines) + 14;
    else if (!it.meta) y += 20;
    if (!a.det.director.empty()) {
        font::draw(f.regular, 26, "Regie: " + a.det.director, x, y, theme::TEXT_DIM);
        y += 44;
    }
    // Schaltflächen
    auto buttons = movie_buttons(a);
    a.detail_focus = std::min(a.detail_focus, (int)buttons.size() - 1);
    float by = std::max(y + 16, 600.0f), bx = x;
    for (int i = 0; i < (int)buttons.size(); i++) {
        bool primary = i == 0;
        float bw = font::width(f.bold, 28, buttons[i].label) + 72;
        bool on = i == a.detail_focus && !a.fix.open && !a.in_cast;
        gfx::rounded_rect(bx, by, bw, 70, 35,
                          on ? rgb(0xffffff, 0.96f) : primary ? rgb(0x3d9bff, 0.85f) : rgb(0xffffff, 0.14f));
        font::draw(f.bold, 28, buttons[i].label, bx + bw / 2, by + 18, on ? rgb(0x0a2a60) : theme::TEXT, font::CENTER);
        if (on) theme::focus_frame(bx, by, bw, 70, 35, a.t);
        bx += bw + 20;
    }
    const Progress *p = a.lib.progress_for(it.video);
    if (p && p->pos > 60 && !p->watched()) {
        progress_bar(x, by + 86, 420, p->fraction(), 1);
        font::draw(f.regular, 22, "noch " + titles::duration_text(p->dur - p->pos), x + 436, by + 76, theme::TEXT_DIM);
    }
    a.cast_shown = std::max(by + 110, 724.0f) + 46 + 200 <= 1010;
    if (a.det.cast.empty()) a.lower_tab = 1;
    if (a.cast_shown) {
        float ly = std::max(by + 110, 724.0f);
        lower_tabs(a, x, ly);
        if (a.lower_tab == 0) cast_row(a, x, ly + 46, pk::SCREEN_W - 2 * x, a.in_cast);
        else similar_row(a, x, ly + 46, pk::SCREEN_W - 2 * x, 120, a.in_cast);
    }
    if (a.in_cast)
        hints({{"x", a.lower_tab == 0 ? "Person anzeigen" : "Öffnen"}, {"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
    else hints({{"x", "Auswählen"}, {"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
}

// --- Serie: Staffeln und Folgen -------------------------------------------------------

void load_seasons(App &a) {
    a.seasons.clear();
    a.seasons_loading = true;
    a.seasons_error.clear();
    a.season_focus = a.episode_focus = 0;
    a.episode_scroll = 0;
    a.in_episodes = false;
    std::string path = a.current.path;
    a.lib.seasons(a.current, [&a, path](std::vector<Season> s, std::string err) {
        if (a.current.path != path) return;
        a.seasons_loading = false;
        a.seasons = std::move(s);
        a.seasons_error = err;
        // Weiter bei der zuletzt gesehenen Folge
        const Progress *best = nullptr;
        std::string best_path;
        for (auto &kv : a.lib.progress)
            if (kv.first.rfind(path + "/", 0) == 0 && (!best || kv.second.at > best->at)) {
                best = &kv.second;
                best_path = kv.first;
            }
        for (int si = 0; si < (int)a.seasons.size(); si++)
            for (int ei = 0; ei < (int)a.seasons[si].episodes.size(); ei++)
                if (a.seasons[si].episodes[ei].path == best_path) {
                    a.season_focus = si;
                    a.episode_focus = best->watched() && ei + 1 < (int)a.seasons[si].episodes.size() ? ei + 1 : ei;
                    a.in_episodes = true;
                }
    });
}

std::string episode_label(const Episode &e) {
    std::string n = e.number >= 0 ? "Folge " + std::to_string(e.number) : "";
    if (!e.title.empty()) return n.empty() ? e.title : n + "  ·  " + e.title;
    if (!n.empty()) return n;
    std::string s = e.name;
    size_t dot = s.rfind('.');
    return dot == std::string::npos ? s : s.substr(0, dot);
}

void play_episode(App &a, int si, int ei, bool resume) {
    const Season &s = a.seasons[si];
    const Episode &e = s.episodes[ei];
    const Progress *p = a.lib.progress_for(e.path);
    double from = resume && p && p->pos > 60 && !p->watched() ? p->pos : 0;
    std::string sub = s.name + "  ·  " + episode_label(e);
    start_playback(a, e.path, a.current.title(), sub, from, SERIES);
    a.next_episode = ei + 1 < (int)s.episodes.size() ? ei + 1 : -1;
}

std::string date_text(const std::string &iso) {  // 2019-03-12 -> 12.03.2019
    if (iso.size() < 10) return iso;
    return iso.substr(8, 2) + "." + iso.substr(5, 2) + "." + iso.substr(0, 4);
}

// Folgenkarte: Standbild (16:9) mit Nummer, Fortschritt und Haken
void episode_card(App &a, const Episode &e, float x, float y, float w, float h, bool on) {
    auto &f = theme::fonts();
    float s = on ? 1.06f : 1.0f;
    float cw = w * s, ch = h * s, cx = x - (cw - w) / 2, cy = y - (ch - h) / 2;
    if (on) gfx::rounded_rect(cx + 6, cy + 12, cw, ch, 10, rgb(0, 0.45f));
    gfx::rounded_rect(cx, cy, cw, ch, 10, rgb(0x16336a, 0.95f));
    const images::Image *img = e.still.empty() ? nullptr : images::get(images::tmdb(e.still, "w300"), 300, true);
    float ia = img ? img->alpha(a.t) : 0;
    if (ia < 1) {
        std::string n = e.number >= 0 ? std::to_string(e.number) : "?";
        font::draw(f.bold, 64, n, cx + cw / 2, cy + ch / 2 - 40, theme::TEXT_FAINT.with_alpha(1 - ia), font::CENTER);
    }
    if (img) {
        gfx::clip_push(cx, cy, cw, ch);
        gfx::image_cover(img->tex, cx, cy, cw, ch, ia * (on ? 1.0f : 0.8f));
        gfx::clip_pop();
    }
    if (e.number >= 0) {  // Nummer unten links
        gfx::vfade(cx, cy + ch * 0.55f, cw, ch * 0.45f, rgb(0x000000), 0, 0.7f);
        font::draw(f.bold, 26, std::to_string(e.number), cx + 16, cy + ch - 42, theme::TEXT);
    }
    const Progress *p = a.lib.progress_for(e.path);
    if (p && p->watched()) {
        gfx::rounded_rect(cx + cw - 50, cy + 10, 40, 40, 20, rgb(0x0c2a5c, 0.92f));
        font::draw(f.bold, 24, "✓", cx + cw - 30, cy + 15, theme::TEXT, font::CENTER);
    } else if (p && p->pos > 60) {
        progress_bar(cx + 12, cy + ch - 14, cw - 24, p->fraction(), 1);
    }
    if (on) theme::focus_frame(cx, cy, cw, ch, 10, a.t);
}

void draw_series(App &a) {
    auto &f = theme::fonts();
    const Item &it = a.current;
    draw_backdrop(a, images::tmdb(it.backdrop, "w1280"), 1.0f);
    const float x = 120, w = 1200;
    float y = 130;
    font::draw(f.bold, 60, font::ellipsize(f.bold, 60, it.title(), pk::SCREEN_W - 2 * x), x, y, theme::TEXT);
    y += 84;
    info_row(a, it, x, y, true);
    y += 50;
    std::string genres = !a.det.genres.empty() ? a.det.genres : it.genres;
    std::string line = genres;
    if (!a.det.director.empty()) line += (line.empty() ? "" : "   ·   ") + std::string("Von ") + a.det.director;
    if (!line.empty()) {
        font::draw(f.regular, 24, font::ellipsize(f.regular, 24, line, w + 300), x, y, theme::TEXT_DIM);
        y += 40;
    }
    if (!it.overview.empty()) font::draw_wrapped(f.regular, 26, it.overview, x, y, w, theme::TEXT, 2);

    if (a.seasons_loading) {
        theme::spinner(pk::SCREEN_W / 2, 660, 24, a.t, theme::TEXT);
        font::draw(f.regular, 28, "Staffeln werden geladen …", pk::SCREEN_W / 2, 700, theme::TEXT_DIM, font::CENTER);
        hints({{"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
        return;
    }
    if (a.seasons.empty()) {
        std::string msg = a.seasons_error.empty() ? "Keine Folgen in diesem Ordner gefunden." : a.seasons_error;
        font::draw(f.regular, 30, msg, pk::SCREEN_W / 2, 660, theme::TEXT_DIM, font::CENTER);
        hints({{"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
        return;
    }
    // Reiter: Staffeln, dann Besetzung und Ähnliche Titel (waagerecht verschiebbar)
    struct Pill {
        std::string label;
        int season, extra;
    };
    std::vector<Pill> pills;
    for (int i = 0; i < (int)a.seasons.size(); i++) {
        const Season &se = a.seasons[i];
        pills.push_back({se.number > 0 ? "Staffel " + std::to_string(se.number) : se.name, i, 0});
    }
    if (!a.det.cast.empty()) pills.push_back({"Besetzung", -1, 1});
    pills.push_back({"Ähnliche Titel", -1, 2});
    float sy = 420;
    std::vector<float> pw;
    float total = 0, fx = 0, fw = 0;
    for (auto &pl : pills) {
        float tw = font::width(f.bold, 28, pl.label) + 52;
        bool on = pl.extra ? a.series_extra == pl.extra : a.series_extra == 0 && pl.season == a.season_focus;
        if (on) fx = total, fw = tw;
        pw.push_back(tw);
        total += tw + 14;
    }
    const float strip = pk::SCREEN_W - 2 * x - 330;  // rechts steht die Folgenzahl
    float off = std::max(0.0f, std::min(fx + fw - strip + 60, total - 14 - strip));
    if (fx - off < 0) off = fx;
    a.pill_scroll = approach(a.pill_scroll, off, a.dt, 14);
    gfx::clip_push(x - 16, sy - 12, strip + 32, 82);
    float sx = x - a.pill_scroll;
    for (size_t i = 0; i < pills.size(); i++) {
        const Pill &pl = pills[i];
        float tw = pw[i];
        bool on = pl.extra ? a.series_extra == pl.extra : a.series_extra == 0 && pl.season == a.season_focus;
        bool foc = on && !a.in_episodes && !a.fix.open;
        if (sx + tw > x - 16 && sx < x + strip + 16) {
            gfx::rounded_rect(sx, sy, tw, 58, 29,
                              foc ? rgb(0xffffff, 0.95f) : on ? rgb(0xffffff, 0.28f) : rgb(0xffffff, 0.08f));
            font::draw(f.bold, 28, pl.label, sx + tw / 2, sy + 12,
                       foc ? rgb(0x0a2a60) : on ? theme::TEXT : theme::TEXT_DIM, font::CENTER);
            if (foc) theme::focus_frame(sx, sy, tw, 58, 29, a.t);
        }
        sx += tw + 14;
    }
    gfx::clip_pop();

    if (a.series_extra == 1) {
        cast_row(a, x, 530, pk::SCREEN_W - 2 * x, a.in_episodes);
        if (a.in_episodes) hints({{"x", "Person anzeigen"}, {"opt", "Zuordnung"}, {"o", "Zurück"}});
        else hints({{"x", "Auswählen"}, {"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
        return;
    }
    if (a.series_extra == 2) {
        similar_row(a, x, 520, pk::SCREEN_W - 2 * x, 190, a.in_episodes);
        if (!a.similar.empty()) {
            const Item &si = a.similar[std::min(a.sim_focus, (int)a.similar.size() - 1)];
            float iy = 840;
            std::string t = si.title() + (si.year.empty() ? "" : "  (" + si.year + ")");
            font::draw(f.bold, 32, font::ellipsize(f.bold, 32, t, pk::SCREEN_W - 2 * x), x, iy, theme::TEXT);
            if (!si.overview.empty())
                font::draw_wrapped(f.regular, 24, si.overview, x, iy + 48, pk::SCREEN_W - 2 * x, theme::TEXT_DIM, 2);
        }
        if (a.in_episodes) hints({{"x", "Öffnen"}, {"opt", "Zuordnung"}, {"o", "Zurück"}});
        else hints({{"x", "Auswählen"}, {"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
        return;
    }

    const Season &s = a.seasons[a.season_focus];
    int watched = 0;
    for (auto &e : s.episodes)
        if (const Progress *p = a.lib.progress_for(e.path); p && p->watched()) watched++;
    font::draw(f.regular, 24,
               std::to_string(s.episodes.size()) + " Folgen  ·  " + std::to_string(watched) + " gesehen",
               pk::SCREEN_W - x, sy + 16, theme::TEXT_FAINT, font::RIGHT);

    // Folgenkarten (waagerecht)
    const float cw = 400, ch = 225, gap = 34, cy = 520;
    const int n = (int)s.episodes.size();
    float target = std::max(0, std::min(a.episode_focus - 1, std::max(0, n - 4)));
    a.episode_scroll = approach(a.episode_scroll, target, a.dt, 14);
    gfx::clip_push(0, cy - 30, pk::SCREEN_W, ch + 110);
    for (int i = 0; i < n; i++) {
        float ex = x + (i - a.episode_scroll) * (cw + gap);
        if (ex > pk::SCREEN_W || ex + cw < 0) continue;
        const Episode &e = s.episodes[i];
        bool on = a.in_episodes && i == a.episode_focus && !a.fix.open;
        episode_card(a, e, ex, cy, cw, ch, on);
        std::string t = !e.title.empty() ? e.title : episode_label(e);
        font::draw(on ? f.bold : f.regular, 24, font::ellipsize(f.bold, 24, t, cw), ex, cy + ch + 20,
                   on ? theme::TEXT : theme::TEXT_DIM);
    }
    gfx::clip_pop();
    // Infos zur gewählten Folge
    const Episode &e = s.episodes[std::min(a.episode_focus, n - 1)];
    float iy = cy + ch + 86;
    std::string head = (s.number > 0 ? "S" + std::to_string(s.number) + " · " : "") +
                       (e.number >= 0 ? "F" + std::to_string(e.number) : std::string());
    if (e.runtime > 0) head += "  ·  " + titles::duration_text(e.runtime * 60.0);
    if (!e.air_date.empty()) head += "  ·  " + date_text(e.air_date);
    head += "  ·  " + titles::size_text(e.size);
    std::string tg = titles::tags(e.name);
    if (!tg.empty()) head += "  ·  " + tg;
    font::draw(f.regular, 24, head, x, iy, theme::TEXT_FAINT);
    const Progress *p = a.lib.progress_for(e.path);
    if (p && p->pos > 60 && !p->watched())
        font::draw(f.regular, 24, "Weiter bei " + titles::clock_text(p->pos) + " von " + titles::clock_text(p->dur),
                   pk::SCREEN_W - x, iy, theme::TEXT_DIM, font::RIGHT);
    iy += 40;
    font::draw(f.bold, 32, font::ellipsize(f.bold, 32, episode_label(e), pk::SCREEN_W - 2 * x), x, iy, theme::TEXT);
    iy += 50;
    if (!e.overview.empty()) font::draw_wrapped(f.regular, 25, e.overview, x, iy, pk::SCREEN_W - 2 * x, theme::TEXT_DIM, 2);

    if (a.in_episodes)
        hints({{"x", "Abspielen"}, {"s", "Von vorn"}, {"t", "Gesehen"}, {"opt", "Zuordnung"}, {"o", "Zurück"}});
    else hints({{"x", "Folgen"}, {"opt", "Zuordnung ändern"}, {"o", "Zurück"}});
}

// --- Player --------------------------------------------------------------------------

void save_position(App &a, bool force = false) {
    if (a.play_path.empty()) return;
    if (!force && a.t - a.last_progress_save < 10) return;
    double pos = a.player.position(), dur = a.player.duration();
    if (dur <= 0 || pos < 5) return;
    a.last_progress_save = a.t;
    a.lib.set_progress(a.play_path, pos, dur);
}

void start_playback(App &a, const std::string &path, const std::string &title, const std::string &subtitle,
                    double from, Screen back) {
    a.play_path = path;
    a.play_title = title;
    a.play_subtitle = subtitle;
    a.play_return = back;
    a.osd_until = a.t + 4;
    a.seek_target = -1;
    a.next_episode = -1;
    a.last_progress_save = a.t;
    std::string url = path.rfind("/", 0) == 0 && a.lib.cfg.configured() ? a.lib.url(path) : path;
#ifndef PK_PS4
    if (const char *local = getenv("HIFLIX_LOCAL")) url = std::string(local) + path;  // Test ohne Server
#endif
    a.player.open(url, a.lib.auth_headers(), from);
    a.screen = PLAYER;
    pk::log("Wiedergabe: %s ab %.0f s", http::redact(url).c_str(), from);
}

void stop_playback(App &a) {
    save_position(a, true);
    a.player.close();
    a.screen = a.play_return;
    a.play_path.clear();
}

void draw_player(App &a) {
    auto &f = theme::fonts();
    a.player.update();
    const gfx::Texture &tex = a.player.texture();
    if (tex.valid()) {
        float asp = a.player.aspect();
        float w = pk::SCREEN_W, h = w / asp;
        if (h > pk::SCREEN_H) {
            h = pk::SCREEN_H;
            w = h * asp;
        }
        gfx::image(tex, (pk::SCREEN_W - w) / 2, (pk::SCREEN_H - h) / 2, w, h, 1.0f, 0, 0, a.player.texture_u1(), 1);
    }
    // Untertitel
    std::string sub = a.player.subtitle_text();
    if (!sub.empty()) {
        auto lines = font::wrap(f.bold, 44, sub, 1500, 4);
        float y = pk::SCREEN_H - 90 - lines.size() * 56 - (a.t < a.osd_until ? 150 : 0);
        for (auto &l : lines) {
            float w = font::width(f.bold, 44, l);
            gfx::rounded_rect(pk::SCREEN_W / 2 - w / 2 - 16, y - 4, w + 32, 58, 6, rgb(0, 0.55f));
            font::draw(f.bold, 44, l, pk::SCREEN_W / 2, y, theme::TEXT, font::CENTER);
            y += 56;
        }
    }
    Player::State st = a.player.state();
    if (st == Player::FAILED) {
        theme::center_message("Wiedergabe nicht möglich", a.player.error());
        hints({{"o", "Zurück"}});
        return;
    }
    if (a.player.buffering() || (st == Player::OPENING)) {
        theme::spinner(pk::SCREEN_W / 2, pk::SCREEN_H / 2, 34, a.t, theme::TEXT);
        if (!tex.valid()) font::draw(f.regular, 30, a.play_title, pk::SCREEN_W / 2, pk::SCREEN_H / 2 + 60, theme::TEXT_DIM, font::CENTER);
    }
    bool osd = a.t < a.osd_until || a.player.paused() || a.seek_target >= 0;
    if (osd) {
        gfx::vfade(0, 0, pk::SCREEN_W, 220, rgb(0), 0.8f, 0);
        gfx::vfade(0, pk::SCREEN_H - 300, pk::SCREEN_W, 300, rgb(0), 0, 0.85f);
        font::draw(f.bold, 44, a.play_title, 96, 56, theme::TEXT);
        if (!a.play_subtitle.empty()) font::draw(f.regular, 30, a.play_subtitle, 96, 116, theme::TEXT_DIM);
        double dur = a.player.duration();
        double pos = a.seek_target >= 0 ? a.seek_target : a.player.position();
        const float bx = 96, bw = pk::SCREEN_W - 192, by = pk::SCREEN_H - 170;
        gfx::rounded_rect(bx, by, bw, 8, 4, rgb(0xffffff, 0.25f));
        float frac = dur > 0 ? (float)(pos / dur) : 0;
        gfx::rounded_rect(bx, by, bw * frac, 8, 4, theme::ACCENT);
        gfx::rounded_rect(bx + bw * frac - 12, by - 8, 24, 24, 12, theme::TEXT);
        font::draw(f.regular, 30, titles::clock_text(pos), bx, by + 26, theme::TEXT);
        if (dur > 0) {
            font::draw(f.regular, 30, "-" + titles::clock_text(std::max(0.0, dur - pos)), bx + bw, by + 26, theme::TEXT,
                       font::RIGHT);
        }
        if (a.player.paused()) {
            // Pausezeichen
            gfx::rounded_rect(pk::SCREEN_W / 2 - 34, pk::SCREEN_H / 2 - 50, 24, 100, 6, rgb(0xffffff, 0.9f));
            gfx::rounded_rect(pk::SCREEN_W / 2 + 10, pk::SCREEN_H / 2 - 50, 24, 100, 6, rgb(0xffffff, 0.9f));
        }
        if (a.seek_target >= 0) {
            double d = a.seek_target - a.player.position();
            char b[32];
            snprintf(b, sizeof b, "%s%s", d >= 0 ? "+" : "-", titles::clock_text(std::fabs(d)).c_str());
            font::draw(f.bold, 40, b, pk::SCREEN_W / 2, pk::SCREEN_H / 2 - 24, theme::TEXT, font::CENTER);
        }
        hints({{"x", a.player.paused() ? "Abspielen" : "Pause"}, {"s", "Ton / Untertitel"}, {"o", "Beenden"}});
    }
    if (a.stats) {
        std::string s = a.player.stats();
        gfx::rounded_rect(80, 180, font::width(f.regular, 24, s) + 40, 50, 8, rgb(0, 0.7f));
        font::draw(f.regular, 24, s, 100, 190, theme::TEXT);
    }
}

void player_input(App &a) {
    pk::Input &in = a.input;
    Player &p = a.player;
    if (in.pressed(pk::BTN_CIRCLE)) {
        if (a.seek_target >= 0) {
            a.seek_target = -1;
            return;
        }
        stop_playback(a);
        return;
    }
    if (p.state() == Player::ENDED) {
        a.lib.set_progress(a.play_path, p.duration(), p.duration());
        int next = a.next_episode;
        a.player.close();
        a.play_path.clear();
        a.screen = a.play_return;
        if (a.play_return == SERIES && next >= 0) {
            a.episode_focus = next;
            play_episode(a, a.season_focus, next, false);
        }
        return;
    }
    if (p.state() != Player::PLAYING) return;
    if (in.any_pressed()) a.osd_until = a.t + 4;
    if (in.pressed(pk::BTN_CROSS)) {
        if (a.seek_target >= 0) {
            p.seek(a.seek_target);
            a.seek_target = -1;
        } else {
            p.set_paused(!p.paused());
        }
    }
    // Spulen: links/rechts 10 s, gehalten schneller; L1/R1 60 s; L2/R2 5 min.
    double step = 0;
    if (in.repeat(pk::BTN_RIGHT)) step = 10;
    if (in.repeat(pk::BTN_LEFT)) step = -10;
    if (in.repeat(pk::BTN_R1)) step = 60;
    if (in.repeat(pk::BTN_L1)) step = -60;
    if (in.pressed(pk::BTN_R2)) step = 300;
    if (in.pressed(pk::BTN_L2)) step = -300;
    if (step != 0) {
        if (a.seek_target < 0) a.seek_target = p.position();
        double dur = p.duration();
        a.seek_target = std::max(0.0, std::min(dur > 0 ? dur - 2 : 1e9, a.seek_target + step));
        a.seek_last_input = a.t;
    }
    // Nach kurzer Ruhe automatisch springen
    if (a.seek_target >= 0 && a.t - a.seek_last_input > 0.9 && !in.held(pk::BTN_LEFT | pk::BTN_RIGHT | pk::BTN_L1 | pk::BTN_R1)) {
        p.seek(a.seek_target);
        a.seek_target = -1;
        a.osd_until = a.t + 2.5;
    }
    if (in.pressed(pk::BTN_TRIANGLE)) a.stats = !a.stats;
    if (in.pressed(pk::BTN_SQUARE)) {
        // Erst Ton, dann Untertitel in einer Liste
        auto at = p.audio_tracks();
        auto stt = p.subtitle_tracks();
        std::vector<std::string> items;
        std::vector<std::pair<int, int>> map;  // (Art, Stream) 0=Ton 1=UT
        int checked = -1;
        for (auto &t : at) {
            if (t.stream == p.audio_track()) checked = (int)items.size();
            items.push_back("Ton: " + t.label);
            map.push_back({0, t.stream});
        }
        items.push_back("Untertitel: Aus");
        map.push_back({1, -1});
        for (auto &t : stt) {
            items.push_back("Untertitel: " + t.label);
            map.push_back({1, t.stream});
        }
        p.set_paused(true);
        show_menu(a, "Ton und Untertitel", items, checked, [&a, map](int i) {
            if (i >= 0) {
                if (map[i].first == 0) a.player.select_audio(map[i].second);
                else a.player.select_subtitle(map[i].second);
                show_toast(a, a.menu.items[i]);
            }
            a.player.set_paused(false);
        });
    }
    save_position(a);
}

// --- Einstellungen ------------------------------------------------------------------

enum SettingRow { SR_USER, SR_PASS, SR_TEST, SR_REFRESH, SR_TMDB, SR_CLEAR, SR_COUNT };

void redraw(void *);

bool edit_text(App &a, const std::string &title, std::string &value, pk::KeyboardKind kind, bool password) {
    std::string v = value;
    int r = pk::keyboard(title, v, kind, password, 128, redraw, nullptr);
    a.input.swallow();
    if (r == 1) {
        value = v;
        return true;
    }
    return false;
}

void draw_settings(App &a) {
    auto &f = theme::fonts();
    theme::header("Einstellungen");
    const float x = 300, w = pk::SCREEN_W - 600, h = 88;
    float y = 200;
    std::string pass_mask(a.lib.cfg.pass.size(), '*');
    if (pass_mask.size() > 16) pass_mask.resize(16);
    std::string scan = a.lib.cached_at ? std::to_string(a.lib.movies.size()) + " Filme, " +
                                             std::to_string(a.lib.series.size()) + " Serien"
                                       : "noch nie";
    std::string tmdb = a.lib.cfg.tmdb_key.empty() ? "nicht gesetzt" : "gesetzt";
    struct Row {
        const char *label;
        std::string value;
        bool enabled;
    } rows[SR_COUNT] = {
        {"HiDrive-Benutzername", a.lib.cfg.user.empty() ? "nicht gesetzt" : a.lib.cfg.user, true},
        {"HiDrive-Passwort", a.lib.cfg.pass.empty() ? "nicht gesetzt" : pass_mask, true},
        {"Anmeldung prüfen", a.checking ? "prüfe …" : "", a.lib.cfg.configured()},
        {"Bibliothek neu einlesen", a.lib.scanning ? "läuft …" : scan, a.lib.cfg.configured()},
        {"TMDB-API-Schlüssel", tmdb, true},
        {"Bild-Cache leeren", "", true},
    };
    for (int i = 0; i < SR_COUNT; i++) {
        theme::list_row(x, y, w, h, rows[i].label, rows[i].value, i == a.setting_focus, a.t, rows[i].enabled);
        y += h + 12;
    }
    y += 30;
    std::string note =
        "HiFlix liest Filme aus /Pigflix/Filme und Serien aus /Pigflix/Serien in deinem HiDrive "
        "(wie PigFlix). Benutzername und Passwort sind die HiDrive-Zugangsdaten; sie werden nur "
        "auf dieser Konsole gespeichert.";
    if (!a.lib.status.empty()) note = "Letzter Fehler: " + a.lib.status;
#ifndef PK_APP_VERSION
#define PK_APP_VERSION "PC"
#endif
    note += "   ·   Version " PK_APP_VERSION;
    font::draw_wrapped(f.regular, 26, note, x, y, w, theme::TEXT_FAINT, 4);
    hints({{"x", "Auswählen"}, {"o", "Zurück"}});
}

void settings_input(App &a) {
    pk::Input &in = a.input;
    if (in.repeat(pk::BTN_UP)) a.setting_focus = (a.setting_focus + SR_COUNT - 1) % SR_COUNT;
    if (in.repeat(pk::BTN_DOWN)) a.setting_focus = (a.setting_focus + 1) % SR_COUNT;
    if (in.pressed(pk::BTN_CIRCLE)) {
        a.screen = HOME;
        return;
    }
    if (!in.pressed(pk::BTN_CROSS)) return;
    Config &c = a.lib.cfg;
    switch (a.setting_focus) {
    case SR_USER:
        if (edit_text(a, "HiDrive-Benutzername", c.user, pk::KB_MAIL, false)) a.lib.save_config();
        break;
    case SR_PASS:
        if (edit_text(a, "HiDrive-Passwort", c.pass, pk::KB_TEXT, true)) {
            a.lib.save_config();
            if (c.configured() && a.lib.movies.empty() && a.lib.series.empty()) {
                a.setting_focus = SR_TEST;
            }
        }
        break;
    case SR_TEST:
        if (!c.configured() || a.checking) break;
        a.checking = true;
        check_login(c, [&a](std::string err) {
            a.checking = false;
            if (err.empty()) {
                show_toast(a, "Anmeldung erfolgreich");
                if (a.lib.movies.empty() && a.lib.series.empty()) a.lib.refresh();
            } else {
                show_dialog(a, "Anmeldung fehlgeschlagen", err, {"OK"});
            }
        });
        break;
    case SR_REFRESH:
        if (!c.configured()) break;
        a.lib.refresh([&a]() {
            if (!a.lib.status.empty()) show_dialog(a, "Einlesen fehlgeschlagen", a.lib.status, {"OK"});
            else show_toast(a, std::to_string(a.lib.movies.size()) + " Filme und " + std::to_string(a.lib.series.size()) +
                                   " Serien gefunden");
        });
        break;
    case SR_TMDB:
        if (edit_text(a, "TMDB-API-Schlüssel (v3)", c.tmdb_key, pk::KB_TEXT, false)) {
            a.lib.save_config();
            for (auto *l : {&a.lib.movies, &a.lib.series})
                for (auto &i : *l) i.tried = 0;
            a.lib.refresh();
        }
        break;
    case SR_CLEAR:
        show_dialog(a, "Bild-Cache leeren", "Alle zwischengespeicherten Poster und Hintergründe löschen?",
                    {"Löschen", "Abbrechen"}, [&a](int b) {
                        if (b != 0) return;
                        // Dateien liegen flach im Cache-Ordner
                        std::string dir = pk::data_path("cache");
                        int n = 0;
                        if (DIR *d = opendir(dir.c_str())) {
                            while (dirent *e = readdir(d)) {
                                if (e->d_name[0] == '.') continue;
                                if (unlink((dir + "/" + e->d_name).c_str()) == 0) n++;
                            }
                            closedir(d);
                        }
                        show_toast(a, std::to_string(n) + " Dateien gelöscht");
                    });
        break;
    }
}

// --- Zuordnung ändern ------------------------------------------------------------------

void run_fix_search(App &a) {
    a.fix.loading = true;
    a.fix.error.clear();
    a.fix.hits.clear();
    a.fix.focus = 0;
    a.fix.scroll = 0;
    std::string path = a.current.path;
    a.lib.search(a.current.series, a.fix.query, [&a, path](std::vector<SearchHit> hits, std::string err) {
        if (a.current.path != path) return;
        a.fix.loading = false;
        a.fix.hits = std::move(hits);
        a.fix.error = err;
        for (int i = 0; i < (int)a.fix.hits.size(); i++)
            if (a.fix.hits[i].id == a.current.tmdb_id) a.fix.focus = i;
    });
}

void open_fix(App &a) {
    std::string q = a.current.title();
    std::string y = titles::year(a.current.name);
    if (!y.empty() && q.find(y) == std::string::npos) q += " " + y;
    if (!edit_text(a, a.current.series ? "Serie suchen (Jahr am Ende hilft)" : "Film suchen (Jahr am Ende hilft)", q,
                   pk::KB_TEXT, false))
        return;
    a.fix.open = true;
    a.fix.query = q;
    run_fix_search(a);
}

void apply_fix(App &a, const SearchHit &h) {
    std::string path = a.current.path;
    bool series = a.current.series;
    a.fix.loading = true;
    a.lib.assign(path, series, h.id, [&a, path, h](std::string err) {
        a.fix.loading = false;
        if (!err.empty()) {
            a.fix.error = err;
            return;
        }
        a.fix.open = false;
        for (auto *list : {&a.lib.movies, &a.lib.series})
            for (auto &i : *list)
                if (i.path == path) a.current = i;
        request_details(a);
        if (a.current.series) load_seasons(a);
        a.visible_key.clear();
        show_toast(a, "Zugeordnet: " + h.title + (h.year.empty() ? "" : " (" + h.year + ")"));
    });
}

void draw_fix(App &a) {
    auto &f = theme::fonts();
    gfx::rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, rgb(0x020a1c, 0.72f));
    const float w = 1180, h = 860, x = (pk::SCREEN_W - w) / 2, y = (pk::SCREEN_H - h) / 2 - 10;
    gfx::rounded_rect(x, y, w, h, 24, rgb(0x0b1c3a, 0.98f));
    gfx::outline(x, y, w, h, 24, 2, rgb(0xffffff, 0.15f));
    font::draw(f.bold, 38, "Zuordnung ändern", x + 48, y + 36, theme::TEXT);
    font::draw(f.regular, 26, "Suche: „" + a.fix.query + "“", x + 48, y + 92, theme::TEXT_DIM);
    font::draw(f.regular, 22, font::ellipsize(f.regular, 22, "Datei: " + a.current.name, w - 96), x + 48, y + 132,
               theme::TEXT_FAINT);
    const float ly = y + 186, row = 136, lh = h - 186 - 30;
    if (a.fix.loading) {
        theme::spinner(x + w / 2, ly + 200, 24, a.t, theme::TEXT);
        return;
    }
    if (!a.fix.error.empty() || a.fix.hits.empty()) {
        font::draw(f.regular, 30, a.fix.error.empty() ? "Keine Treffer. Mit □ anders suchen." : a.fix.error, x + w / 2,
                   ly + 180, theme::TEXT_DIM, font::CENTER);
        theme::hints({{"s", "Neue Suche"}, {"o", "Abbrechen"}});
        return;
    }
    const int vis = (int)(lh / row);
    float target = std::max(0, std::min(a.fix.focus - vis / 2, (int)a.fix.hits.size() - vis));
    a.fix.scroll = approach(a.fix.scroll, target, a.dt, 14);
    gfx::clip_push(x, ly - 6, w, lh + 6);
    for (int i = 0; i < (int)a.fix.hits.size(); i++) {
        float ry = ly + (i - a.fix.scroll) * row;
        if (ry + row < ly || ry > ly + lh) continue;
        const SearchHit &hit = a.fix.hits[i];
        bool on = i == a.fix.focus;
        float rx = x + 32, rw = w - 64;
        gfx::rounded_rect(rx, ry, rw, row - 12, 12, on ? rgb(0xffffff, 0.16f) : rgb(0xffffff, 0.04f));
        const images::Image *img = hit.poster.empty() ? nullptr : images::get(images::tmdb(hit.poster, "w154"), 154, true);
        gfx::rounded_rect(rx + 12, ry + 10, 70, 104, 6, rgb(0x16336a));
        if (img) gfx::image_cover(img->tex, rx + 12, ry + 10, 70, 104, img->alpha(a.t));
        std::string t = hit.title + (hit.year.empty() ? "" : "  (" + hit.year + ")");
        font::draw(f.bold, 28, font::ellipsize(f.bold, 28, t, rw - 300), rx + 104, ry + 14, theme::TEXT);
        if (hit.id == a.current.tmdb_id)
            font::draw(f.bold, 22, "aktuell", rx + rw - 24, ry + 18, theme::ACCENT, font::RIGHT);
        if (!hit.overview.empty())
            font::draw_wrapped(f.regular, 22, hit.overview, rx + 104, ry + 56, rw - 130, theme::TEXT_DIM, 2);
        if (on) theme::focus_frame(rx, ry, rw, row - 12, 12, a.t);
    }
    gfx::clip_pop();
    theme::hints({{"x", "Übernehmen"}, {"s", "Neue Suche"}, {"o", "Abbrechen"}});
}

bool fix_input(App &a) {
    if (!a.fix.open) return false;
    pk::Input &in = a.input;
    if (in.pressed(pk::BTN_CIRCLE)) {
        a.fix.open = false;
        return true;
    }
    if (a.fix.loading) return true;
    if (in.pressed(pk::BTN_SQUARE)) {
        std::string q = a.fix.query;
        if (edit_text(a, "Neue Suche", q, pk::KB_TEXT, false)) {
            a.fix.query = q;
            run_fix_search(a);
        }
        return true;
    }
    int n = (int)a.fix.hits.size();
    if (n == 0) return true;
    if (in.repeat(pk::BTN_UP) && a.fix.focus > 0) a.fix.focus--;
    if (in.repeat(pk::BTN_DOWN) && a.fix.focus < n - 1) a.fix.focus++;
    if (in.pressed(pk::BTN_CROSS)) apply_fix(a, a.fix.hits[a.fix.focus]);
    return true;
}

// --- Startseite: Eingabe ----------------------------------------------------------

void open_item(App &a, const Item &it) {
    if (a.screen == HOME) a.history.clear();
    a.current = it;
    a.detail_focus = 0;
    a.lower_tab = 0;
    a.series_extra = 0;
    a.in_episodes = false;
    a.in_cast = false;
    a.cast_focus = 0;
    a.cast_scroll = 0;
    request_details(a);
    if (it.series) {
        a.screen = SERIES;
        load_seasons(a);
    } else {
        a.screen = DETAIL;
    }
}

// --- Startseite: Banner und Reihen ------------------------------------------------------

// Folgenbezeichnung aus dem Dateipfad ("S2 · Folge 5")
std::string episode_hint(const std::string &video) {
    size_t slash = video.rfind('/');
    std::string file = video.substr(slash + 1);
    std::string dir = slash == std::string::npos ? "" : video.substr(0, slash);
    std::string season_dir = dir.substr(dir.rfind('/') + 1);
    int sn = titles::season(season_dir);
    if (sn < 0) sn = titles::season(file);
    int ep = titles::episode(file);
    std::string out;
    if (sn >= 0) out = "S" + std::to_string(sn);
    if (ep >= 0) out += (out.empty() ? "" : " · ") + std::string("Folge ") + std::to_string(ep);
    if (out.empty()) {
        size_t dot = file.rfind('.');
        out = dot == std::string::npos ? file : file.substr(0, dot);
    }
    return out;
}

void build_rows(App &a) {
    std::string key = std::to_string(a.lib.movies.size()) + "|" + std::to_string(a.lib.series.size()) + "|" +
                      std::to_string((uintptr_t)a.lib.movies.data()) + "|" + std::to_string((uintptr_t)a.lib.series.data()) +
                      "|" + std::to_string(a.lib.progress.size());
    int with_meta = 0;
    for (auto &m : a.lib.movies) with_meta += m.meta;
    for (auto &m : a.lib.series) with_meta += m.meta;
    key += "|" + std::to_string(with_meta);
    if (key == a.rows_key) return;
    // Auswahl merken (Reihentitel + Pfad)
    std::string keep_row, keep_path;
    if (a.row_focus < (int)a.rows.size()) {
        auto &r = a.rows[a.row_focus];
        keep_row = r.title;
        if (r.focus < (int)r.e.size()) keep_path = r.e[r.focus].key;  // Zeiger können veraltet sein
    }
    a.rows_key = key;
    a.rows.clear();
    using Row = App::StartRow;
    auto add = [&](Row r) {
        for (auto &e : r.e) e.key = e.item->path + "|" + e.video;
        if (!r.e.empty()) a.rows.push_back(std::move(r));
    };
    Row cont{"Weiterschauen", true, {}};
    for (auto &cw : a.lib.continue_watching(20)) cont.e.push_back({cw.second, cw.first});
    add(std::move(cont));
    auto top = [&](const std::vector<Item> &src, std::function<bool(const Item &, const Item &)> less,
                   std::function<bool(const Item &)> keep, size_t n) {
        std::vector<const Item *> v;
        for (auto &i : src)
            if (keep(i)) v.push_back(&i);
        std::stable_sort(v.begin(), v.end(), [&](const Item *x, const Item *y) { return less(*x, *y); });
        if (v.size() > n) v.resize(n);
        return v;
    };
    auto newest = [](const Item &x, const Item &y) { return x.modified > y.modified; };
    auto best = [](const Item &x, const Item &y) { return x.rating > y.rating; };
    auto any = [](const Item &) { return true; };
    Row nm{"Neu hinzugefügt", false, {}};
    for (auto *i : top(a.lib.movies, newest, any, 20)) nm.e.push_back({i, ""});
    add(std::move(nm));
    Row ns{"Serien – zuletzt geändert", false, {}};
    for (auto *i : top(a.lib.series, newest, any, 20)) ns.e.push_back({i, ""});
    add(std::move(ns));
    Row bm{"Am besten bewertet", false, {}};
    for (auto *i : top(a.lib.movies, best, [](const Item &i) { return i.rating >= 7; }, 20)) bm.e.push_back({i, ""});
    add(std::move(bm));
    static const char *GENRES[] = {"Komödie", "Action", "Krimi", "Thriller", "Science Fiction", "Animation",
                                   "Familie", "Horror", "Abenteuer", "Drama", "Dokumentarfilm"};
    int genre_rows = 0;
    for (const char *g : GENRES) {
        if (genre_rows >= 7) break;
        Row gr{g, false, {}};
        std::vector<const Item *> v;
        for (auto *list : {&a.lib.movies, &a.lib.series})
            for (auto &i : *list)
                if (i.genres.find(g) != std::string::npos) v.push_back(&i);
        if (v.size() < 6) continue;
        std::stable_sort(v.begin(), v.end(), [](const Item *x, const Item *y) { return x->rating > y->rating; });
        if (v.size() > 20) v.resize(20);
        for (auto *i : v) gr.e.push_back({i, ""});
        add(std::move(gr));
        genre_rows++;
    }
    a.row_focus = 0;
    for (int r = 0; r < (int)a.rows.size(); r++)
        if (a.rows[r].title == keep_row) {
            a.row_focus = r;
            for (int i = 0; i < (int)a.rows[r].e.size(); i++)
                if (a.rows[r].e[i].key == keep_path) a.rows[r].focus = i;
        }
    a.rows_scroll = (float)a.row_focus;
}

const App::StartEntry *start_focused(App &a) {
    if (a.rows.empty()) return nullptr;
    auto &r = a.rows[std::min(a.row_focus, (int)a.rows.size() - 1)];
    if (r.e.empty()) return nullptr;
    return &r.e[std::min(r.focus, (int)r.e.size() - 1)];
}

void draw_start(App &a) {
    build_rows(a);
    auto &f = theme::fonts();
    const App::StartEntry *fe = start_focused(a);
    const Item *fi = fe ? fe->item : nullptr;
    draw_backdrop(a, fi ? images::tmdb(fi->backdrop, "w1280") : "", 1.0f);
    // Banner: Titel, Infos, Inhalt
    if (fi) {
        const float x = 120, w = 1100;
        float y = 170;
        auto tl = font::wrap(f.bold, 64, fi->title(), w, 2);
        for (auto &l : tl) {
            font::draw(f.bold, 64, l, x, y, theme::TEXT);
            y += 76;
        }
        std::string m = meta_line(*fi);
        if (fi->series) m = "Serie" + (m.empty() ? "" : "   ·   " + m);
        if (!m.empty()) {
            font::draw(f.regular, 28, m, x, y + 4, theme::TEXT_DIM);
            y += 50;
        }
        if (!fe->video.empty()) {
            const Progress *p = a.lib.progress_for(fe->video);
            std::string t = fi->series ? "Weiter mit " + episode_hint(fe->video) : "Weiterschauen";
            if (p) t += "  ·  noch " + titles::duration_text(p->dur - p->pos);
            font::draw(f.bold, 28, t, x, y + 4, theme::ACCENT);
            y += 50;
        }
        if (!fi->overview.empty()) font::draw_wrapped(f.regular, 27, fi->overview, x, y + 6, w, theme::TEXT, 3);
    }
    // Reihen: die gewählte steht immer an derselben Stelle
    const float base_y = 610, step = 360, x0 = 120;
    a.rows_scroll = approach(a.rows_scroll, (float)a.row_focus, a.dt, 12);
    gfx::clip_push(0, base_y - 60, pk::SCREEN_W, pk::SCREEN_H - base_y + 60);
    for (int r = 0; r < (int)a.rows.size(); r++) {
        float ry = base_y + (r - a.rows_scroll) * step;
        if (ry < base_y - step || ry > pk::SCREEN_H) continue;
        App::StartRow &row = a.rows[r];
        bool row_on = r == a.row_focus;
        float row_alpha = ry < base_y - 10 ? std::max(0.0f, 1 - (base_y - ry) / 200) : 1.0f;
        font::draw(f.bold, 30, row.title, x0, ry - 50, theme::TEXT.with_alpha((row_on ? 1.0f : 0.7f) * row_alpha));
        const float cw = row.wide ? 400 : 190, ch = row.wide ? 225 : 285, gap = row.wide ? 28 : 24;
        int vis = (int)((pk::SCREEN_W - x0) / (cw + gap));
        float target = std::max(0, std::min(row.focus - 2, (int)row.e.size() - vis + 1));
        row.scroll = approach(row.scroll, std::max(0.0f, target), a.dt, 14);
        for (int i = 0; i < (int)row.e.size(); i++) {
            float x = x0 + (i - row.scroll) * (cw + gap);
            if (x > pk::SCREEN_W || x + cw < -40) continue;
            const App::StartEntry &e = row.e[i];
            bool on = row_on && i == row.focus && !a.menu.open && !a.dialog.open;
            float s = on ? 1.07f : 1.0f;
            float w = cw * s, h = ch * s, px = x - (w - cw) / 2, py = ry - (h - ch) / 2;
            if (on) gfx::rounded_rect(px + 6, py + 12, w, h, 10, rgb(0, 0.45f));
            if (row.wide) {
                const images::Image *img = e.item->backdrop.empty()
                                               ? nullptr
                                               : images::get(images::tmdb(e.item->backdrop, "w780"), 780, ry < pk::SCREEN_H);
                gfx::rounded_rect(px, py, w, h, 10, rgb(0x16336a, 0.95f * row_alpha));
                if (img) {
                    gfx::clip_push(px, py, w, h);
                    gfx::image_cover(img->tex, px, py, w, h, img->alpha(a.t) * row_alpha);
                    gfx::clip_pop();
                }
                gfx::vfade(px, py + h * 0.45f, w, h * 0.55f, rgb(0), 0, 0.8f * row_alpha);
                std::string t = e.item->title();
                font::draw(f.bold, 26, font::ellipsize(f.bold, 26, t, w - 32), px + 16, py + h - 78, theme::TEXT.with_alpha(row_alpha));
                std::string sub = e.item->series ? episode_hint(e.video) : e.item->year;
                font::draw(f.regular, 22, sub, px + 16, py + h - 44, theme::TEXT_DIM.with_alpha(row_alpha));
                if (const Progress *p = a.lib.progress_for(e.video)) progress_bar(px + 16, py + h - 14, w - 32, p->fraction(), row_alpha);
            } else {
                draw_poster(*e.item, px, py, w, h, (on ? 1.0f : 0.88f) * row_alpha, ry < pk::SCREEN_H);
            }
            if (on) theme::focus_frame(px, py, w, h, row.wide ? 10 : 6, a.t);
        }
    }
    gfx::clip_pop();
    // Unten abdunkeln, damit die Tastenhinweise lesbar bleiben
    gfx::vfade(0, pk::SCREEN_H - 190, pk::SCREEN_W, 190, rgb(0x041838), 0, 0.97f);
}

void start_input(App &a) {
    pk::Input &in = a.input;
    if (a.rows.empty()) return;
    int nr = (int)a.rows.size();
    if (in.repeat(pk::BTN_UP) && a.row_focus > 0) a.row_focus--;
    if (in.repeat(pk::BTN_DOWN) && a.row_focus < nr - 1) a.row_focus++;
    App::StartRow &row = a.rows[a.row_focus];
    int n = (int)row.e.size();
    if (in.repeat(pk::BTN_LEFT) && row.focus > 0) row.focus--;
    if (in.repeat(pk::BTN_RIGHT) && row.focus < n - 1) row.focus++;
    const App::StartEntry *fe = start_focused(a);
    if (!fe) return;
    if (in.pressed(pk::BTN_CROSS)) {
        if (!fe->video.empty()) {
            const Progress *p = a.lib.progress_for(fe->video);
            std::string sub = fe->item->series ? episode_hint(fe->video) : fe->item->year;
            a.current = *fe->item;
            start_playback(a, fe->video, fe->item->title(), sub, p ? p->pos : 0, HOME);
            a.next_episode = -1;
        } else {
            open_item(a, *fe->item);
        }
    }
    if (in.pressed(pk::BTN_TRIANGLE)) open_item(a, *fe->item);
}

void home_input(App &a) {
    pk::Input &in = a.input;
    const int n = (int)a.visible.size();
    int &fc = a.focus[a.tab];
    if (in.pressed(pk::BTN_L1) || in.pressed(pk::BTN_R1)) {
        a.tab = (Tab)((a.tab + (in.pressed(pk::BTN_R1) ? 1 : TAB_COUNT - 1)) % TAB_COUNT);
        a.visible_key.clear();
        rebuild_visible(a);
        return;
    }
    const bool home = a.tab == TAB_HOME;
    if (home) {
        start_input(a);
        if (in.pressed(pk::BTN_SQUARE)) {  // Suche gilt für Filme
            a.tab = TAB_MOVIES;
            a.visible_key.clear();
        }
    }
    if (n > 0 && !home) {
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
        if (in.pressed(pk::BTN_CROSS)) {
            if (const Item *it = focused_item(a)) open_item(a, *it);
            return;
        }
    }
    if (in.pressed(pk::BTN_TRIANGLE) && !home) {
        a.coverflow = !a.coverflow;
        a.flow[a.tab] = (float)fc;
        a.lib.cfg.coverflow = a.coverflow;
        a.lib.save_config();
    }
    if (in.pressed(pk::BTN_SQUARE)) {
        std::string q = a.filter;
        if (edit_text(a, "Suchen", q, pk::KB_TEXT, false)) {
            a.filter = q;
            a.focus[a.tab] = 0;
            a.visible_key.clear();
        }
    }
    if (in.pressed(pk::BTN_OPTIONS)) {
        std::vector<std::string> items;
        for (int i = 0; i < SORT_COUNT; i++) items.push_back(std::string("Sortieren: ") + SORT_NAMES[i]);
        items.push_back("Bibliothek neu einlesen");
        items.push_back("Einstellungen");
        show_menu(a, "Optionen", items, a.sort, [&a](int i) {
            if (i < 0) return;
            if (i < SORT_COUNT) {
                a.sort = (Sort)i;
                a.visible_key.clear();
            } else if (i == SORT_COUNT) {
                a.lib.refresh([&a]() {
                    if (!a.lib.status.empty()) show_dialog(a, "Einlesen fehlgeschlagen", a.lib.status, {"OK"});
                });
            } else {
                a.screen = SETTINGS;
                a.setting_focus = 0;
            }
        });
    }
    if (in.pressed(pk::BTN_CIRCLE) && !a.filter.empty()) {
        a.filter.clear();
        a.visible_key.clear();
    }
}

void draw_home(App &a) {
    rebuild_visible(a);
    auto &f = theme::fonts();
    if (!a.lib.cfg.configured()) {
        draw_tabs(a);
        theme::center_message("Willkommen bei HiFlix",
                              "Melde dich mit deinen HiDrive-Zugangsdaten an. Filme und Serien werden aus "
                              "/Pigflix/Filme und /Pigflix/Serien gelesen.");
        hints({{"x", "Anmelden"}});
        return;
    }
    if (a.tab == TAB_HOME && !(a.lib.movies.empty() && a.lib.series.empty())) {
        draw_start(a);
        draw_tabs(a);
        const App::StartEntry *fe = start_focused(a);
        if (fe && !fe->video.empty())
            hints({{"x", "Weiterschauen"}, {"t", "Details"}, {"s", "Suchen"}, {"opt", "Optionen"}});
        else hints({{"x", "Öffnen"}, {"s", "Suchen"}, {"opt", "Optionen"}});
        return;
    }
    if (a.visible.empty()) {
        draw_tabs(a);
        if (a.lib.scanning) theme::center_message("Bibliothek wird eingelesen …", "", true, a.t);
        else if (!a.filter.empty()) theme::center_message("Keine Treffer für \"" + a.filter + "\"");
        else if (!a.lib.status.empty()) theme::center_message("HiDrive nicht erreichbar", a.lib.status);
        else theme::center_message(a.tab == TAB_MOVIES ? "Keine Filme gefunden" : "Keine Serien gefunden",
                                   "Lege Videos in /Pigflix/Filme bzw. Serienordner in /Pigflix/Serien ab.");
        hints({{"opt", "Optionen"}, {"L1", ""}, {"R1", "Filme / Serien"}});
        return;
    }
    if (a.coverflow) draw_coverflow(a);
    else draw_grid(a);
    draw_tabs(a);
    std::vector<std::pair<std::string, std::string>> h = {{"x", "Öffnen"},
                                                          {"t", a.coverflow ? "Raster" : "Coverflow"},
                                                          {"s", "Suchen"},
                                                          {"opt", "Optionen"}};
    if (!a.filter.empty()) h.push_back({"o", "Suche löschen"});
    hints(h);
    (void)f;
}

// --- Menü / Dialog ----------------------------------------------------------------------

void draw_menu(App &a) {
    auto &f = theme::fonts();
    Menu &m = a.menu;
    gfx::rect(0, 0, pk::SCREEN_W, pk::SCREEN_H, rgb(0, 0.45f));
    const float w = 760, row = 72;
    const int max_rows = 9;
    int rows = std::min((int)m.items.size(), max_rows);
    float h = 120 + rows * row + 30;
    float x = pk::SCREEN_W - w - 0, y = 0;
    // Seitenleiste rechts wie das PS4-Optionsmenü
    gfx::rect(x, y, w, pk::SCREEN_H, rgb(0x0b1d3f, 0.97f));
    gfx::hfade(x - 40, 0, 40, pk::SCREEN_H, rgb(0), 0, 0.4f);
    font::draw(f.bold, 36, m.title, x + 56, 120, theme::TEXT);
    int first = std::max(0, std::min(m.focus - max_rows / 2, (int)m.items.size() - max_rows));
    float ry = 200;
    for (int i = first; i < std::min((int)m.items.size(), first + max_rows); i++) {
        bool on = i == m.focus;
        if (on) gfx::rect(x, ry, w, row, rgb(0xffffff, 0.16f));
        if (i == m.checked) {
            gfx::rounded_rect(x + 40, ry + row / 2 - 7, 14, 14, 7, theme::ACCENT);
        }
        font::draw(f.regular, 30, font::ellipsize(f.regular, 30, m.items[i], w - 140), x + 76, ry + 18,
                   on ? theme::TEXT : theme::TEXT_DIM);
        if (on) theme::focus_frame(x + 8, ry + 2, w - 16, row - 4, 4, a.t);
        ry += row;
    }
    (void)h;
    theme::hints({{"x", "Auswählen"}, {"o", "Zurück"}});
}

bool overlay_input(App &a) {
    pk::Input &in = a.input;
    if (!a.dialog.open && !a.menu.open && fix_input(a)) return true;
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
        return true;
    }
    if (a.menu.open) {
        Menu &m = a.menu;
        int n = (int)m.items.size();
        if (in.repeat(pk::BTN_UP)) m.focus = (m.focus + n - 1) % n;
        if (in.repeat(pk::BTN_DOWN)) m.focus = (m.focus + 1) % n;
        int result = -2;
        if (in.pressed(pk::BTN_CROSS)) result = m.focus;
        if (in.pressed(pk::BTN_CIRCLE) || in.pressed(pk::BTN_OPTIONS)) result = -1;
        if (result != -2) {
            auto done = m.done;
            m.open = false;
            if (done) done(result);
        }
        return true;
    }
    return false;
}

// --- Rahmen -------------------------------------------------------------------------

void draw(App &a) {
    gfx::begin(a.screen == PLAYER ? rgb(0) : theme::BG_BOTTOM);
    if (a.screen != PLAYER) theme::background(a.t);
    switch (a.screen) {
    case HOME: draw_home(a); break;
    case DETAIL: draw_detail(a); break;
    case SERIES: draw_series(a); break;
    case PLAYER: draw_player(a); break;
    case SETTINGS: draw_settings(a); break;
    case PERSON: draw_person(a); break;
    }
    if (a.fix.open) draw_fix(a);
    if (a.menu.open) draw_menu(a);
    if (a.t < a.toast_until) {
        auto &f = theme::fonts();
        float w = font::width(f.regular, 30, a.toast) + 80;
        gfx::rounded_rect((pk::SCREEN_W - w) / 2, pk::SCREEN_H - 250, w, 70, 35, rgb(0x0b1c3a, 0.94f));
        font::draw(f.regular, 30, a.toast, pk::SCREEN_W / 2, pk::SCREEN_H - 233, theme::TEXT, font::CENTER);
    }
    if (a.dialog.open) theme::dialog(a.dialog.title, a.dialog.text, a.dialog.buttons, a.dialog.focus, a.t);
    gfx::end();
}

void redraw(void *) {
    App &a = *g_app;
    double now = pk::now();
    a.dt = (float)std::min(0.1, now - a.t);
    a.t = now;
    jobs::run_main();
    images::frame(a.t);
    draw(a);
    pk::present();
}

bool handle_input(App &a) {
    if (overlay_input(a)) return true;
    pk::Input &in = a.input;
    switch (a.screen) {
    case HOME:
        if (!a.lib.cfg.configured() && in.pressed(pk::BTN_CROSS)) {
            a.screen = SETTINGS;
            a.setting_focus = SR_USER;
            return true;
        }
        if (in.pressed(pk::BTN_CIRCLE) && a.filter.empty()) {
            show_dialog(a, "HiFlix beenden?", "", {"Beenden", "Abbrechen"}, [](int b) {
                if (b == 0) g_app->screen = (Screen)-1;
            });
            return true;
        }
        home_input(a);
        break;
    case DETAIL: {
        if (in.pressed(pk::BTN_OPTIONS)) {
            open_fix(a);
            break;
        }
        if (in.pressed(pk::BTN_CIRCLE)) {
            go_back(a);
            break;
        }
        if ((in.pressed(pk::BTN_L1) || in.pressed(pk::BTN_R1)) && !a.det.cast.empty()) a.lower_tab ^= 1;
        if (a.in_cast) {
            bool cast = a.lower_tab == 0;
            int n = cast ? (int)a.det.cast.size() : (int)a.similar.size();
            int &fc = cast ? a.cast_focus : a.sim_focus;
            if (in.repeat(pk::BTN_LEFT) && fc > 0) fc--;
            if (in.repeat(pk::BTN_RIGHT) && fc < n - 1) fc++;
            if (in.pressed(pk::BTN_UP)) a.in_cast = false;
            else if (in.pressed(pk::BTN_CROSS) && n > 0) {
                if (cast) open_person(a, a.det.cast[fc]);
                else open_related(a, a.similar[fc]);
            }
            break;
        }
        auto b = movie_buttons(a);
        if (in.repeat(pk::BTN_LEFT) && a.detail_focus > 0) a.detail_focus--;
        if (in.repeat(pk::BTN_RIGHT) && a.detail_focus < (int)b.size() - 1) a.detail_focus++;
        if (in.pressed(pk::BTN_DOWN) && a.cast_shown) a.in_cast = true;
        if (in.pressed(pk::BTN_CROSS)) b[std::min(a.detail_focus, (int)b.size() - 1)].action();
        break;
    }
    case SERIES: {
        if (in.pressed(pk::BTN_CIRCLE)) {
            if (a.in_episodes) a.in_episodes = false;
            else go_back(a);
            break;
        }
        if (in.pressed(pk::BTN_OPTIONS)) {
            open_fix(a);
            break;
        }
        if (a.seasons.empty()) break;
        int ns = (int)a.seasons.size();
        // Reiter: Staffeln, Besetzung (falls vorhanden), Ähnliche Titel
        std::vector<int> extras;
        if (!a.det.cast.empty()) extras.push_back(1);
        extras.push_back(2);
        int npills = ns + (int)extras.size();
        int cur = a.season_focus;
        for (int k = 0; k < (int)extras.size(); k++)
            if (a.series_extra == extras[k]) cur = ns + k;
        auto set_pill = [&](int p) {
            if (p < 0 || p >= npills) return;
            if (p < ns) {
                if (a.series_extra != 0 || p != a.season_focus) {
                    a.series_extra = 0;
                    if (p != a.season_focus) {
                        a.season_focus = p;
                        a.episode_focus = 0;
                        a.episode_scroll = 0;
                    }
                }
            } else {
                a.series_extra = extras[p - ns];
            }
        };
        if (a.series_extra == 0) {
            if (in.pressed(pk::BTN_L1) && a.season_focus > 0) set_pill(a.season_focus - 1);
            if (in.pressed(pk::BTN_R1) && a.season_focus < ns - 1) set_pill(a.season_focus + 1);
        }
        if (!a.in_episodes) {
            if (in.repeat(pk::BTN_LEFT)) set_pill(cur - 1);
            if (in.repeat(pk::BTN_RIGHT)) set_pill(cur + 1);
            if (in.pressed(pk::BTN_DOWN) || in.pressed(pk::BTN_CROSS)) a.in_episodes = true;
            break;
        }
        if (in.pressed(pk::BTN_UP)) {
            a.in_episodes = false;
            break;
        }
        if (a.series_extra != 0) {
            bool cast = a.series_extra == 1;
            int n = cast ? (int)a.det.cast.size() : (int)a.similar.size();
            int &fc = cast ? a.cast_focus : a.sim_focus;
            if (in.repeat(pk::BTN_LEFT) && fc > 0) fc--;
            if (in.repeat(pk::BTN_RIGHT) && fc < n - 1) fc++;
            if (in.pressed(pk::BTN_CROSS) && n > 0) {
                if (cast) open_person(a, a.det.cast[fc]);
                else open_related(a, a.similar[fc]);
            }
            break;
        }
        int ne = (int)a.seasons[a.season_focus].episodes.size();
        if (in.repeat(pk::BTN_LEFT) && a.episode_focus > 0) a.episode_focus--;
        if (in.repeat(pk::BTN_RIGHT) && a.episode_focus < ne - 1) a.episode_focus++;
        if (in.pressed(pk::BTN_CROSS)) play_episode(a, a.season_focus, a.episode_focus, true);
        if (in.pressed(pk::BTN_SQUARE)) play_episode(a, a.season_focus, a.episode_focus, false);
        if (in.pressed(pk::BTN_TRIANGLE)) {
            const Episode &e = a.seasons[a.season_focus].episodes[a.episode_focus];
            const Progress *p = a.lib.progress_for(e.path);
            if (p && p->watched()) {
                a.lib.progress.erase(e.path);
                a.lib.save_progress();
            } else {
                a.lib.set_progress(e.path, 1, 1);
            }
        }
        break;
    }
    case PLAYER: player_input(a); break;
    case SETTINGS: settings_input(a); break;
    case PERSON: person_input(a); break;
    }
    return (int)a.screen >= 0;
}

}  // namespace

int main() {
    pk::AppInfo info{"HiFlix", "/data/hiflix"};
    if (!pk::init(info)) return 1;
    if (!gfx::init()) return 1;
    theme::Fonts fonts;
    theme::load(fonts);
    http::init();

    static App app;
    g_app = &app;
    App &a = app;
    a.t = pk::now();
    a.lib.load();
    a.coverflow = a.lib.cfg.coverflow;
    // Bibliothek beim Start auffrischen (Cache wird sofort gezeigt)
    if (a.lib.cfg.configured()) a.lib.refresh();

    while (!pk::should_quit()) {
        a.input.update(pk::poll(), pk::now());
        if (!handle_input(a)) break;
        if ((int)a.screen < 0) break;
        redraw(nullptr);
    }
    if (a.screen == PLAYER) save_position(a, true);
    a.player.close();
    pk::shutdown();
    return 0;
}
