// PinLock - Einstellungs-App für das PinLock-Plugin.
//
// Spiele und Bibliotheksordner auswählen, die beim Start eine PIN verlangen,
// PIN ändern und das GoldHEN-Plugin einrichten. Die App selbst ist ebenfalls
// durch die PIN geschützt.

#include "../../../ps4kit/src/font.h"
#include "../../../ps4kit/src/gfx.h"
#include "../../../ps4kit/src/image.h"
#include "../../../ps4kit/src/input.h"
#include "../../../ps4kit/src/jobs.h"
#include "../../../ps4kit/src/pk.h"
#include "../../../ps4kit/src/pinpad.h"
#include "../../../ps4kit/src/system.h"
#include "../../../ps4kit/src/theme.h"
#include "games.h"
#include "plugin_setup.h"

extern "C" {
#include "../../common/pinlock_config.h"
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>

using gfx::rgb;

namespace {

enum Tab { TAB_GAMES, TAB_FOLDERS, TAB_SETTINGS, TAB_COUNT };
const char *TAB_NAMES[TAB_COUNT] = {"Spiele", "Ordner", "Einstellungen"};

enum Settings { S_PLUGIN, S_PIN, S_TRIES, S_LOCKOUT, S_UNLOCK_ALL, S_REMOVE, S_COUNT };

struct Dialog {
    bool open = false;
    std::string title, text;
    std::vector<std::string> buttons;
    int focus = 0;
    std::function<void(int)> done;  // gewählte Schaltfläche, -1 = abgebrochen
};

struct App {
    bool modal = false;  // Ziffernblock offen: eigene Tastenhinweise ausblenden
    pl_config cfg;
    std::string cfg_path, state_path;
    Library lib;
    PluginStatus plugin;

    Tab tab = TAB_GAMES;
    int game_focus = 0, folder_focus = 0, setting_focus = 0;
    float game_scroll = 0, folder_scroll = 0;
    float tab_anim = 0;

    std::map<std::string, gfx::Texture> icons;
    std::map<std::string, bool> icon_requested;
    jobs::Pool *pool = nullptr;  // lebt bis zum Prozessende (Threads warten darin)

    Dialog dialog;
    pk::Input input;
    double t = 0, last = 0;
    bool unlocked = false;
    std::string toast;
    double toast_until = 0;
};

App *g_app;

// --- Konfiguration ------------------------------------------------------------

void save(App &a) {
    if (!pl_config_save(&a.cfg, a.cfg_path.c_str())) {
        a.toast = "Speichern fehlgeschlagen!";
        a.toast_until = a.t + 3;
    }
}

bool folder_remembered(App &a, const std::string &name) {
    for (int i = 0; i < a.cfg.n_folders; i++)
        if (name == a.cfg.folders[i]) return true;
    return false;
}

void remember_folder(App &a, const std::string &name, bool on) {
    if (on) {
        if (folder_remembered(a, name) || a.cfg.n_folders >= PL_MAX_FOLDERS) return;
        snprintf(a.cfg.folders[a.cfg.n_folders++], PL_NAME_LEN, "%s", name.c_str());
    } else {
        for (int i = 0; i < a.cfg.n_folders; i++) {
            if (name == a.cfg.folders[i]) {
                memmove(a.cfg.folders[i], a.cfg.folders[i + 1], (size_t)(a.cfg.n_folders - i - 1) * PL_NAME_LEN);
                a.cfg.n_folders--;
                return;
            }
        }
    }
}

const Game *find_game(App &a, const std::string &id) {
    for (auto &g : a.lib.games)
        if (g.id == id) return &g;
    return nullptr;
}

// Neue Spiele in gemerkten Ordnern automatisch mitsperren.
int sync_folders(App &a) {
    int added = 0;
    for (auto &f : a.lib.folders) {
        if (!folder_remembered(a, f.name)) continue;
        for (auto &id : f.members) {
            if (pl_is_locked(&a.cfg, id.c_str())) continue;
            const Game *g = find_game(a, id);
            pl_lock(&a.cfg, id.c_str(), g ? g->name.c_str() : "");
            added++;
        }
    }
    return added;
}

int locked_in(App &a, const Folder &f) {
    int n = 0;
    for (auto &id : f.members) n += pl_is_locked(&a.cfg, id.c_str());
    return n;
}

// --- Zeichnen -------------------------------------------------------------------

void redraw_frame(void *);

void show_dialog(App &a, const std::string &title, const std::string &text, std::vector<std::string> buttons,
                 std::function<void(int)> done = nullptr) {
    a.dialog.open = true;
    a.dialog.title = title;
    a.dialog.text = text;
    a.dialog.buttons = std::move(buttons);
    a.dialog.focus = 0;
    a.dialog.done = std::move(done);
}

void request_icon(App &a, const Game &g) {
    if (g.icon.empty() || a.icon_requested[g.id]) return;
    a.icon_requested[g.id] = true;
    std::string id = g.id, path = g.icon;
    a.pool->post([id, path]() {
        auto px = std::make_shared<image::Pixels>(image::load_file(path, 256, 256));
        jobs::post_main([id, px]() {
            if (px->ok()) g_app->icons[id] = gfx::texture_create(px->w, px->h, px->rgba.data());
        });
    });
}

void draw_tabs(App &a) {
    auto &f = theme::fonts();
    float y = 140;
    float x = 96 + theme::button_icon("L1", 96 + 17, y + 22, 34, theme::TEXT_FAINT) + 28;
    for (int i = 0; i < TAB_COUNT; i++) {
        bool on = i == a.tab;
        float w = font::width(f.bold, 32, TAB_NAMES[i]);
        font::draw(on ? f.bold : f.regular, 32, TAB_NAMES[i], x, y, on ? theme::TEXT : theme::TEXT_FAINT);
        if (on) gfx::rounded_rect(x, y + 50, w, 4, 2, theme::TEXT);
        x += w + 56;
    }
    theme::button_icon("R1", x - 56 + 28 + 17, y + 22, 34, theme::TEXT_FAINT);
}

constexpr int COLS = 6;
constexpr float TILE = 220, GAP = 44, GRID_Y = 250;
constexpr float GRID_X = (pk::SCREEN_W - (COLS * TILE + (COLS - 1) * GAP)) / 2;

void draw_games(App &a) {
    auto &f = theme::fonts();
    if (a.lib.games.empty()) {
        theme::center_message("Keine Spiele gefunden", a.lib.note.empty() ? "Ist GoldHEN aktiv?" : a.lib.note);
        return;
    }
    int rows = ((int)a.lib.games.size() + COLS - 1) / COLS;
    int focus_row = a.game_focus / COLS;
    float target = std::max(0.0f, std::min((float)focus_row - 1, (float)std::max(0, rows - 3)));
    a.game_scroll = pk::approach(a.game_scroll, target, 1 / 60.0f, 12);
    gfx::clip_push(0, GRID_Y - 40, pk::SCREEN_W, pk::SCREEN_H - GRID_Y - 70);
    for (size_t i = 0; i < a.lib.games.size(); i++) {
        int r = (int)i / COLS, c = (int)i % COLS;
        float y = GRID_Y + (r - a.game_scroll) * (TILE + GAP + 50);
        if (y < GRID_Y - TILE - 100 || y > pk::SCREEN_H) continue;
        float x = GRID_X + c * (TILE + GAP);
        const Game &g = a.lib.games[i];
        request_icon(a, g);
        bool focused = (int)i == a.game_focus && !a.dialog.open;
        bool locked = pl_is_locked(&a.cfg, g.id.c_str());
        float s = focused ? 1.08f : 1.0f;
        float tw = TILE * s, tx = x - (tw - TILE) / 2, ty = y - (tw - TILE) / 2;
        auto it = a.icons.find(g.id);
        if (it != a.icons.end()) {
            gfx::image(it->second, tx, ty, tw, tw, locked ? 0.55f : 1.0f);
        } else {
            gfx::rounded_rect(tx, ty, tw, tw, 6, theme::PANEL);
            font::draw_wrapped(f.regular, 24, g.name, tx + 14, ty + 14, tw - 28, theme::TEXT_DIM, 4);
        }
        if (locked) {
            gfx::rect(tx, ty, tw, tw, rgb(0x000000, 0.25f));
            gfx::rounded_rect(tx + tw - 66, ty + 12, 54, 54, 27, rgb(0x0b1c3a, 0.9f));
            theme::lock_icon(tx + tw - 39, ty + 40, 30, theme::TEXT);
        }
        if (focused) {
            theme::focus_frame(tx, ty, tw, tw, 2, a.t);
            font::draw(f.bold, 26, font::ellipsize(f.bold, 26, g.name, TILE + GAP), x + TILE / 2, ty + tw + 14,
                       theme::TEXT, font::CENTER);
        }
    }
    gfx::clip_pop();
    // Zähler
    char buf[64];
    snprintf(buf, sizeof buf, "%d von %zu gesperrt", a.cfg.n_titles, a.lib.games.size());
    font::draw(f.regular, 28, buf, pk::SCREEN_W - 96, 150, theme::TEXT_DIM, font::RIGHT);
}

void draw_folders(App &a) {
    auto &f = theme::fonts();
    if (a.lib.folders.empty()) {
        theme::center_message("Keine Ordner gefunden",
                              a.lib.note.empty() ? "Lege Ordner in der PS4-Bibliothek an (Optionen-Taste auf einem Spiel)."
                                                 : a.lib.note);
        return;
    }
    const float x = 140, w = pk::SCREEN_W - 280, h = 96, top = 250;
    float target = std::max(0, a.folder_focus - 4);
    a.folder_scroll = pk::approach(a.folder_scroll, target, 1 / 60.0f, 12);
    gfx::clip_push(0, top - 20, pk::SCREEN_W, pk::SCREEN_H - top - 90);
    for (size_t i = 0; i < a.lib.folders.size(); i++) {
        const Folder &fo = a.lib.folders[i];
        float y = top + (i - a.folder_scroll) * (h + 10);
        if (y < top - h - 20 || y > pk::SCREEN_H) continue;
        int locked = locked_in(a, fo), n = (int)fo.members.size();
        char val[96];
        if (n == 0) snprintf(val, sizeof val, "leer");
        else if (locked == n) snprintf(val, sizeof val, "%d Spiele - gesperrt", n);
        else if (locked == 0) snprintf(val, sizeof val, "%d Spiele - offen", n);
        else snprintf(val, sizeof val, "%d Spiele - %d gesperrt", n, locked);
        bool focused = (int)i == a.folder_focus && !a.dialog.open;
        theme::list_row(x, y, w, h, fo.name, val, focused, a.t);
        if (n > 0 && locked == n) theme::lock_icon(x + w - 32 - font::width(f.regular, 30, val) - 40, y + h / 2, 30,
                                                    theme::TEXT_DIM);
    }
    gfx::clip_pop();
    font::draw(f.regular, 26, "Gesperrte Ordner sperren neu hinzugefügte Spiele beim nächsten Öffnen der App mit.",
               x, pk::SCREEN_H - 150, theme::TEXT_FAINT);
}

std::string plugin_text(const PluginStatus &p) {
    if (!p.goldhen_dir) return "GoldHEN fehlt";
    if (p.ready()) return "Aktiv";
    if (p.prx_present && !p.prx_current) return "Update verfügbar";
    return "Nicht eingerichtet";
}

void draw_settings(App &a) {
    auto &f = theme::fonts();
    const float x = 140, w = pk::SCREEN_W - 280, h = 96, top = 250;
    char tries[32], lock[48];
    snprintf(tries, sizeof tries, "\xE2\x80\xB9  %d  \xE2\x80\xBA", a.cfg.tries);
    if (a.cfg.lockout_min == 0) snprintf(lock, sizeof lock, "\xE2\x80\xB9  keine  \xE2\x80\xBA");
    else snprintf(lock, sizeof lock, "\xE2\x80\xB9  %d Min.  \xE2\x80\xBA", a.cfg.lockout_min);
    struct Row {
        const char *label;
        std::string value;
    } rows[S_COUNT] = {
        {"Plugin in GoldHEN", plugin_text(a.plugin)},
        {"PIN ändern", ""},
        {"Fehlversuche bis zur Wartezeit", tries},
        {"Wartezeit nach Fehlversuchen", lock},
        {"Alle Sperren aufheben", ""},
        {"Plugin aus GoldHEN entfernen", ""},
    };
    for (int i = 0; i < S_COUNT; i++)
        theme::list_row(x, top + i * (h + 10), w, h, rows[i].label, rows[i].value, i == a.setting_focus && !a.dialog.open,
                        a.t);
    std::string info = "Quelle der Spieleliste: " + (a.lib.source.empty() ? std::string("keine") : a.lib.source);
    if (!a.lib.note.empty()) info += "  -  " + a.lib.note;
    font::draw(f.regular, 26, info, x, pk::SCREEN_H - 150, theme::TEXT_FAINT);
    if (!a.plugin.ready())
        font::draw(f.regular, 26, "Nach dem Einrichten die PS4 neu starten und GoldHEN laden, damit das Plugin aktiv wird.",
                   x, pk::SCREEN_H - 190, theme::TEXT_DIM);
}

void draw_scene(App &a) {
    theme::background(a.t);
    theme::header("PinLock", "Jugendschutz");
    if (a.unlocked) {
        draw_tabs(a);
        switch (a.tab) {
        case TAB_GAMES: draw_games(a); break;
        case TAB_FOLDERS: draw_folders(a); break;
        default: draw_settings(a); break;
        }
        std::vector<std::pair<std::string, std::string>> h;
        if (a.tab == TAB_GAMES) h = {{"x", "Sperren / Entsperren"}, {"o", "Beenden"}};
        else if (a.tab == TAB_FOLDERS) h = {{"x", "Ordner sperren / entsperren"}, {"o", "Beenden"}};
        else h = {{"x", "Auswählen"}, {"o", "Beenden"}};
        if (!a.modal) theme::hints(h);
    }
    if (a.t < a.toast_until) {
        auto &f = theme::fonts();
        float w = font::width(f.regular, 30, a.toast) + 80;
        gfx::rounded_rect((pk::SCREEN_W - w) / 2, pk::SCREEN_H - 290, w, 70, 35, rgb(0x0b1c3a, 0.94f));
        font::draw(f.regular, 30, a.toast, pk::SCREEN_W / 2, pk::SCREEN_H - 273, theme::TEXT, font::CENTER);
    }
    if (a.dialog.open) theme::dialog(a.dialog.title, a.dialog.text, a.dialog.buttons, a.dialog.focus, a.t);
}

void draw(App &a) {
    gfx::begin(theme::BG_BOTTOM);
    draw_scene(a);
    gfx::end();
}

void redraw_frame(void *) {
    App &a = *g_app;
    a.t = pk::now();
    jobs::run_main();
    draw(a);
    pk::present();
}

// --- PIN-Abfragen -------------------------------------------------------------------

// Fragt eine PIN ab. "" = abgebrochen.
std::string ask_pin(const std::string &title) {
    std::string pin;
    g_app->modal = true;
    int r = pinpad::run(title, pin, 8, [](void *) {
        App &a = *g_app;
        a.t = pk::now();
        jobs::run_main();
        draw_scene(a);
    }, nullptr);
    g_app->modal = false;
    g_app->input.swallow();
    if (r != 1) return "";
    return pin;
}

void random_salt(char out[17]) {
    static const char hx[] = "0123456789abcdef";
    uint64_t x = (uint64_t)(pk::now() * 1e6) ^ ((uint64_t)pk::unix_time() << 20) ^ (uint64_t)(uintptr_t)out;
    for (int i = 0; i < 16; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        out[i] = hx[x & 15];
    }
    out[16] = 0;
}

// Neue PIN zweimal abfragen. true = gesetzt.
bool set_new_pin(App &a) {
    for (;;) {
        std::string p1 = ask_pin("Neue PIN (4 bis 8 Ziffern)");
        if (p1.empty()) return false;
        if (p1.size() < 4 || p1.find_first_not_of("0123456789") != std::string::npos) {
            a.toast = "Die PIN muss aus 4 bis 8 Ziffern bestehen.";
            a.toast_until = a.t + 3;
            continue;
        }
        std::string p2 = ask_pin("PIN wiederholen");
        if (p2.empty()) return false;
        if (p1 != p2) {
            a.toast = "Die PINs stimmen nicht überein.";
            a.toast_until = a.t + 3;
            continue;
        }
        char salt[17];
        random_salt(salt);
        pl_set_pin(&a.cfg, p1.c_str(), salt);
        save(a);
        a.toast = "PIN gespeichert";
        a.toast_until = a.t + 2.5;
        return true;
    }
}

// Start: PIN verlangen (mit demselben Fehlversuchszähler wie das Plugin).
bool unlock_app(App &a) {
    pl_state st;
    for (;;) {
        pl_state_load(&st, a.state_path.c_str());
        int64_t now = pk::unix_time();
        if (st.until > now) {
            int min = (int)((st.until - now + 59) / 60);
            char msg[128];
            snprintf(msg, sizeof msg, "Zu viele Fehlversuche. Bitte in %d Minute%s erneut versuchen.", min,
                     min == 1 ? "" : "n");
            pk::notify(msg);
            return false;
        }
        std::string pin = ask_pin(st.fails == 0 ? "PinLock - PIN eingeben" : "Falsche PIN - erneut eingeben");
        if (pin.empty()) return false;
        if (pl_check_pin(&a.cfg, pin.c_str())) {
            st.fails = 0;
            st.until = 0;
            pl_state_save(&st, a.state_path.c_str());
            return true;
        }
        st.fails++;
        if (st.fails >= a.cfg.tries) {
            st.fails = 0;
            st.until = a.cfg.lockout_min > 0 ? now + a.cfg.lockout_min * 60 : 0;
        }
        pl_state_save(&st, a.state_path.c_str());
    }
}

// --- Eingabe ------------------------------------------------------------------------

void toggle_game(App &a) {
    if (a.lib.games.empty()) return;
    const Game &g = a.lib.games[a.game_focus];
    if (pl_is_locked(&a.cfg, g.id.c_str())) pl_unlock(&a.cfg, g.id.c_str());
    else if (!pl_lock(&a.cfg, g.id.c_str(), g.name.c_str())) {
        a.toast = "Zu viele gesperrte Spiele.";
        a.toast_until = a.t + 3;
        return;
    }
    save(a);
}

void toggle_folder(App &a) {
    if (a.lib.folders.empty()) return;
    const Folder &f = a.lib.folders[a.folder_focus];
    bool all = !f.members.empty() && locked_in(a, f) == (int)f.members.size();
    if (all) {
        for (auto &id : f.members) pl_unlock(&a.cfg, id.c_str());
        remember_folder(a, f.name, false);
        a.toast = "Ordner \"" + f.name + "\" entsperrt";
    } else {
        for (auto &id : f.members) {
            const Game *g = find_game(a, id);
            pl_lock(&a.cfg, id.c_str(), g ? g->name.c_str() : "");
        }
        remember_folder(a, f.name, true);
        a.toast = "Ordner \"" + f.name + "\" gesperrt";
    }
    a.toast_until = a.t + 2.5;
    save(a);
}

void activate_setting(App &a) {
    switch (a.setting_focus) {
    case S_PLUGIN: {
        if (a.plugin.ready()) {
            show_dialog(a, "Plugin ist aktiv", "Das PinLock-Plugin ist in GoldHEN eingetragen und aktuell.", {"OK"});
            break;
        }
        std::string err = plugin_install();
        a.plugin = plugin_status();
        if (err.empty())
            show_dialog(a, "Plugin eingerichtet",
                        "Starte die PS4 neu und lade GoldHEN, damit gesperrte Spiele nach der PIN fragen.", {"OK"});
        else show_dialog(a, "Einrichten fehlgeschlagen", err, {"OK"});
        break;
    }
    case S_PIN:
        set_new_pin(a);
        break;
    case S_UNLOCK_ALL:
        show_dialog(a, "Alle Sperren aufheben?", "Alle Spiele werden entsperrt und gemerkte Ordner vergessen.",
                    {"Aufheben", "Abbrechen"}, [](int b) {
                        if (b != 0) return;
                        App &a = *g_app;
                        a.cfg.n_titles = 0;
                        a.cfg.n_folders = 0;
                        save(a);
                        a.toast = "Alle Sperren aufgehoben";
                        a.toast_until = a.t + 2.5;
                    });
        break;
    case S_REMOVE:
        show_dialog(a, "Plugin entfernen?",
                    "Das Plugin wird aus GoldHEN ausgetragen. Gesperrte Spiele starten dann ohne PIN.",
                    {"Entfernen", "Abbrechen"}, [](int b) {
                        if (b != 0) return;
                        App &a = *g_app;
                        std::string err = plugin_remove();
                        a.plugin = plugin_status();
                        a.toast = err.empty() ? "Plugin entfernt" : err;
                        a.toast_until = a.t + 3;
                    });
        break;
    default: break;
    }
}

void adjust_setting(App &a, int dir) {
    if (a.setting_focus == S_TRIES) {
        a.cfg.tries = std::clamp(a.cfg.tries + dir, 1, 10);
        save(a);
    } else if (a.setting_focus == S_LOCKOUT) {
        static const int steps[] = {0, 1, 2, 5, 10, 15, 30, 60};
        int idx = 0;
        for (int i = 0; i < 8; i++)
            if (steps[i] <= a.cfg.lockout_min) idx = i;
        idx = std::clamp(idx + dir, 0, 7);
        a.cfg.lockout_min = steps[idx];
        save(a);
    }
}

bool handle_input(App &a) {
    pk::Input &in = a.input;
    if (a.dialog.open) {
        Dialog &d = a.dialog;
        if (in.repeat(pk::BTN_LEFT)) d.focus = std::max(0, d.focus - 1);
        if (in.repeat(pk::BTN_RIGHT)) d.focus = std::min((int)d.buttons.size() - 1, d.focus + 1);
        if (in.pressed(pk::BTN_CROSS) || in.pressed(pk::BTN_CIRCLE)) {
            int choice = in.pressed(pk::BTN_CROSS) ? d.focus : -1;
            d.open = false;
            if (d.done) d.done(choice);
        }
        return true;
    }
    if (in.pressed(pk::BTN_CIRCLE)) return false;  // App beenden
    if (in.pressed(pk::BTN_R1)) a.tab = (Tab)((a.tab + 1) % TAB_COUNT);
    if (in.pressed(pk::BTN_L1)) a.tab = (Tab)((a.tab + TAB_COUNT - 1) % TAB_COUNT);
    switch (a.tab) {
    case TAB_GAMES: {
        int n = (int)a.lib.games.size();
        if (!n) break;
        if (in.repeat(pk::BTN_RIGHT) && a.game_focus + 1 < n) a.game_focus++;
        if (in.repeat(pk::BTN_LEFT) && a.game_focus > 0) a.game_focus--;
        if (in.repeat(pk::BTN_DOWN)) a.game_focus = std::min(n - 1, a.game_focus + COLS);
        if (in.repeat(pk::BTN_UP) && a.game_focus >= COLS) a.game_focus -= COLS;
        if (in.pressed(pk::BTN_CROSS)) toggle_game(a);
        break;
    }
    case TAB_FOLDERS: {
        int n = (int)a.lib.folders.size();
        if (!n) break;
        if (in.repeat(pk::BTN_DOWN) && a.folder_focus + 1 < n) a.folder_focus++;
        if (in.repeat(pk::BTN_UP) && a.folder_focus > 0) a.folder_focus--;
        if (in.pressed(pk::BTN_CROSS)) toggle_folder(a);
        break;
    }
    default:
        if (in.repeat(pk::BTN_DOWN) && a.setting_focus + 1 < S_COUNT) a.setting_focus++;
        if (in.repeat(pk::BTN_UP) && a.setting_focus > 0) a.setting_focus--;
        if (in.repeat(pk::BTN_LEFT)) adjust_setting(a, -1);
        if (in.repeat(pk::BTN_RIGHT)) adjust_setting(a, +1);
        if (in.pressed(pk::BTN_CROSS)) activate_setting(a);
        break;
    }
    return true;
}

}  // namespace

int main() {
    pk::AppInfo info{"PinLock", "/data/pinlock"};
    if (!pk::init(info)) return 1;
    if (!gfx::init()) return 1;
    theme::Fonts fonts;
    theme::load(fonts);
    pk::jailbreak();

    static App app;
    g_app = &app;
    App &a = app;
    a.pool = new jobs::Pool(2, 512 * 1024);
    a.cfg_path = pk::data_path("config.ini");
    a.state_path = pk::data_path("state");
    pl_config_load(&a.cfg, a.cfg_path.c_str());
    a.plugin = plugin_status();
    a.t = pk::now();

    // Erster Start: PIN festlegen. Sonst: PIN verlangen.
    if (!pl_has_pin(&a.cfg)) {
        show_dialog(a, "Willkommen bei PinLock",
                    "Lege zuerst eine PIN fest. Sie schützt gesperrte Spiele und diese App.", {"PIN festlegen"});
        while (a.dialog.open && !pk::should_quit()) {
            a.input.update(pk::poll(), pk::now());
            handle_input(a);
            redraw_frame(nullptr);
        }
        if (!set_new_pin(a)) {
            pk::shutdown();
            return 0;
        }
    } else if (!unlock_app(a)) {
        pk::shutdown();
        return 0;
    }
    a.unlocked = true;

    a.lib = load_library(pk::data_path(""));
    int added = sync_folders(a);
    if (added > 0) {
        save(a);
        a.toast = std::to_string(added) + " neue Spiele in gesperrten Ordnern mitgesperrt";
        a.toast_until = a.t + 4;
    }
    if (!a.plugin.ready() && a.plugin.goldhen_dir) a.setting_focus = S_PLUGIN;

    while (!pk::should_quit()) {
        a.input.update(pk::poll(), pk::now());
        if (!handle_input(a)) break;
        redraw_frame(nullptr);
    }
    pk::shutdown();
    return 0;
}
