// KbdTest: probiert die System-Tastatur (sceImeDialog) in verschiedenen
// Varianten aus und protokolliert alles nach /data/kbdtest/log.txt.
#include "gfx.h"
#include "input.h"
#include "pk.h"
#include "theme.h"

#include <cstring>
#include <string>
#include <vector>
#include <cstdio>

#ifndef KBD_DATA
#define KBD_DATA "/data/kbdtest"
#endif
#ifndef KBD_TITLE
#define KBD_TITLE "Tastatur-Test"
#endif
#ifndef PK_APP_VERSION
#define PK_APP_VERSION "PC"
#endif

#ifdef PK_PS4
#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#endif

namespace {

enum Wait { REDRAW, SLEEP, ASYNC, ASYNC_NOPAD };
enum UserMode { INITIAL, FOREGROUND, LOGIN_LIST };

struct Variant {
    const char *name;
    Wait wait;
    int type;       // 0 Standard, 1 Basic Latin, 2 URL, 3 Mail, 4 Zahl
    uint32_t option;
    int max_len;
    UserMode user;
    bool title;
    bool static_buf;
};

const Variant VARIANTS[] = {
    {"1  Wie HiFlix (neu zeichnen, Standard)", REDRAW, 0, 0, 128, INITIAL, true, false},
    {"2  Warten ohne Neuzeichnen", SLEEP, 0, 0, 128, INITIAL, true, false},
    {"3  Asynchron im Hauptloop (wie Jellyfin)", ASYNC, 0, 0, 128, INITIAL, true, false},
    {"4  Asynchron, Controller nicht lesen", ASYNC_NOPAD, 0, 0, 128, INITIAL, true, false},
    {"5  Benutzer: Vordergrund-Benutzer", REDRAW, 0, 0, 128, FOREGROUND, true, false},
    {"6  Benutzer: erster angemeldeter", REDRAW, 0, 0, 128, LOGIN_LIST, true, false},
    {"7  Ohne Titel", REDRAW, 0, 0, 128, INITIAL, false, false},
    {"8  Max. 16 Zeichen", REDRAW, 0, 0, 16, INITIAL, true, false},
    {"9  Typ Basic Latin", REDRAW, 1, 0, 128, INITIAL, true, false},
    {"10 Typ Zahl", REDRAW, 4, 0, 128, INITIAL, true, false},
    {"11 Typ Mail", REDRAW, 3, 0, 128, INITIAL, true, false},
    {"12 Statischer Puffer", REDRAW, 0, 0, 128, INITIAL, true, true},
    {"13 Statischer Puffer + ohne Neuzeichnen", SLEEP, 0, 0, 128, INITIAL, true, true},
};
const int N = sizeof(VARIANTS) / sizeof(VARIANTS[0]);

theme::Fonts g_fonts;
pk::Input g_in;
int g_focus = 0;
std::vector<std::string> g_result(N + 1);
bool g_soft_next = false;

void draw(double t) {
    gfx::begin(theme::BG_BOTTOM);
    theme::background(t);
    theme::header(KBD_TITLE, "Version " PK_APP_VERSION);
    float x = 150, y = 150, w = 1620, h = 56;
    for (int i = 0; i <= N; i++) {
        std::string label = i < N ? VARIANTS[i].name
                                  : (g_soft_next ? "Nächster Start ohne Piglet: AN" : "Nächster Start ohne Piglet: aus");
        theme::list_row(x, y + i * (h + 4), w, h, label, g_result[i], i == g_focus, t);
    }
    font::draw(g_fonts.regular, 24,
               "Zeile wählen, Kreuz drücken, ein paar Buchstaben tippen und mit der Eingabetaste bestätigen. "
               "Ergebnis steht rechts und in /data/kbdtest/log.txt.",
               x, 1000, theme::TEXT_DIM);
    theme::hints({{"x", "Testen"}, {"o", "Beenden"}});
    gfx::end();
    pk::present();
}

#ifdef PK_PS4
bool g_ime_ready = false;
uint16_t g_static_buf[257];

void to16(const std::string &s, std::vector<uint16_t> &o) {
    o.clear();
    for (unsigned char c : s) o.push_back(c < 0x80 ? c : '?');
    o.push_back(0);
}

std::string from16(const uint16_t *b) {
    std::string s;
    for (; *b; b++) s += *b < 0x80 ? (char)*b : '?';
    return s;
}

std::string run(const Variant &v, double &t) {
    if (!g_ime_ready) {
        int libime = sceSysmoduleLoadModule(ORBIS_SYSMODULE_LIBIME);
        int backend = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_BACKEND);
        pk::log("Module: LibIme 0x%08X, ImeBackend 0x%08X", libime, backend);
        int ime = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
        int cd = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
        int init = sceCommonDialogInitialize();
        pk::log("Module: Ime %d, CommonDialog %d, Init 0x%08X", ime, cd, init);
        g_ime_ready = true;
    }
    int32_t user = -1, r = 0;
    if (v.user == INITIAL) r = sceUserServiceGetInitialUser(&user);
    else if (v.user == FOREGROUND) r = sceUserServiceGetForegroundUser(&user);
    else {
        OrbisUserServiceLoginUserIdList l;
        memset(&l, 0, sizeof l);
        r = sceUserServiceGetLoginUserIdList(&l);
        user = l.userId[0];
    }
    pk::log("[%s] Benutzer %d (rc 0x%08X)", v.name, user, r);

    std::vector<uint16_t> dyn(v.max_len + 1, 0), title;
    uint16_t *buf = v.static_buf ? g_static_buf : dyn.data();
    memset(buf, 0, (v.max_len + 1) * 2);
    to16("Testeingabe", title);

    OrbisImeDialogSetting p;
    memset(&p, 0, sizeof p);
    p.userId = (uint32_t)user;
    p.type = (OrbisImeType)v.type;
    p.supportedLanguages = 0;
    p.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    p.option = v.option;
    p.maxTextLength = (uint32_t)v.max_len;
    p.inputTextBuffer = (wchar_t *)buf;
    p.posx = 960;
    p.posy = 540;
    p.horizontalAlignment = ORBIS_H_CENTER;
    p.verticalAlignment = ORBIS_V_CENTER;
    if (v.title) p.title = (const wchar_t *)title.data();
    int rc = sceImeDialogInit(&p, nullptr);
    pk::log("  Init 0x%08X", rc);
    if (rc < 0) {
        char b[64];
        snprintf(b, sizeof b, "Init-Fehler 0x%08X", rc);
        return b;
    }
    int last = -1, frames = 0;
    double start = pk::now();
    for (;;) {
        int st = sceImeDialogGetStatus();
        if (st != last) pk::log("  Status %d nach %.2f s (Bild %d)", st, pk::now() - start, frames);
        last = st;
        if (st == ORBIS_DIALOG_STATUS_STOPPED) break;
        if (st != ORBIS_DIALOG_STATUS_RUNNING && pk::now() - start > 5) break;
        frames++;
        if (v.wait == SLEEP) {
            sceKernelUsleep(16000);
        } else {
            if (v.wait == ASYNC) g_in.update(pk::poll(), pk::now());
            t = pk::now();
            draw(t);
        }
    }
    OrbisDialogResult res;
    memset(&res, 0, sizeof res);
    int gr = sceImeDialogGetResult(&res);
    std::string text = from16(buf);
    pk::log("  Ergebnis rc 0x%08X, endstatus %d, Text \"%s\"", gr, (int)res.endstatus, text.c_str());
    sceImeDialogTerm();
    g_in.swallow();
    if (res.endstatus == ORBIS_DIALOG_OK) return "OK: \"" + text + "\"";
    char b[96];
    snprintf(b, sizeof b, "%s nach %.1f s (Text \"%s\")", res.endstatus == 1 ? "Abgebrochen" : "Beendet",
             pk::now() - start, text.c_str());
    return b;
}
#else
std::string run(const Variant &, double &) { return "nur auf der PS4"; }
#endif

}  // namespace

int main() {
    pk::AppInfo info{KBD_TITLE, KBD_DATA};
    if (!pk::init(info)) return 1;
    if (!gfx::init()) return 1;
    theme::load(g_fonts);
    g_soft_next = pk::file_exists(pk::data_path("software-render"));
    pk::log("Zeichenweg: %s", gfx::is_software() ? "Software" : "Piglet");
    double t = pk::now();
    while (!pk::should_quit()) {
        g_in.update(pk::poll(), pk::now());
        if (g_in.pressed(pk::BTN_CIRCLE)) break;
        if (g_in.repeat(pk::BTN_DOWN)) g_focus = (g_focus + 1) % (N + 1);
        if (g_in.repeat(pk::BTN_UP)) g_focus = (g_focus + N) % (N + 1);
        if (g_in.pressed(pk::BTN_CROSS)) {
            if (g_focus < N) {
                g_result[g_focus] = run(VARIANTS[g_focus], t);
            } else {
                g_soft_next = !g_soft_next;
                if (g_soft_next) pk::write_file(pk::data_path("software-render"), "");
                else remove(pk::data_path("software-render").c_str());
                g_result[N] = "gilt nach Neustart der App";
            }
        }
        t = pk::now();
        draw(t);
    }
    pk::shutdown();
    return 0;
}
