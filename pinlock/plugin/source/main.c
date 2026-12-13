// PinLock - GoldHEN-Plugin
//
// Wird von GoldHEN in jedes Spiel geladen ([default] in plugins.ini). Steht die
// Title-ID in /data/pinlock/config.ini unter [locked], fragt das Plugin vor dem
// Spielstart per Systemtastatur (Ziffernblock, verdeckt) die PIN ab. Bei falscher
// PIN oder Abbruch wird das Spiel beendet.
//
// Die Systemdialoge werden zur Laufzeit geladen (sceKernelDlsym), damit das
// Plugin keine festen Abhängigkeiten in Spiele hineinzieht, die nicht gesperrt
// sind. Spiele, die selbst später CommonDialog/UserService initialisieren,
// bekommen per Hook "0" statt "bereits initialisiert".

#include "plugin_common.h"
#include "Common.h"
#include "pinlock_config.h"

#include <orbis/Sysmodule.h>
#include <orbis/_types/ime_dialog.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

attr_public const char *g_pluginName = "pinlock";
attr_public const char *g_pluginDesc = "Sperrt einzelne Spiele mit einer PIN";
attr_public const char *g_pluginAuth = "mirko";
attr_public u32 g_pluginVersion = 0x00000100;  // 1.00

#define PIN_MAX 8
#define SYS_LIB "/system/common/lib/"

// Sony benutzt UTF-16 als wchar_t.
typedef uint16_t wc16;

typedef int32_t (*fn_void)(void);
typedef int32_t (*fn_user_init)(void *);
typedef int32_t (*fn_get_user)(int32_t *);
typedef int32_t (*fn_ime_init)(const OrbisImeDialogSetting *, OrbisImeSettingsExtended *);
typedef int32_t (*fn_ime_status)(void);
typedef int32_t (*fn_ime_result)(OrbisDialogResult *);

static fn_void p_common_init;
static fn_user_init p_user_init;
static fn_get_user p_get_user;
static fn_ime_init p_ime_init;
static fn_ime_status p_ime_status;
static fn_ime_result p_ime_result;
static fn_void p_ime_term;

static Detour d_common_init = {DetourMode_x64};
static Detour d_user_init = {DetourMode_x64};
static bool g_hooked;


// --- Hooks: Doppelte Initialisierung durch das Spiel ist kein Fehler ---------

static int32_t common_init_hook(void) {
    int32_t r = Detour_Stub(&d_common_init, fn_void);
    return r < 0 ? 0 : r;
}

static int32_t user_init_hook(void *p) {
    int32_t r = Detour_Stub(&d_user_init, fn_user_init, p);
    return r < 0 ? 0 : r;
}

// --- Hilfsfunktionen ---------------------------------------------------------

static int load_lib(const char *name) {
    char path[128];
    snprintf(path, sizeof path, SYS_LIB "%s", name);
    int h = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
    if (h < 0) final_printf("[pinlock] %s nicht ladbar: 0x%08x\n", name, h);
    return h;
}

static bool sym(int h, const char *name, void *out) {
    if (sceKernelDlsym(h, name, (void **)out) != 0 || !*(void **)out) {
        final_printf("[pinlock] Symbol fehlt: %s\n", name);
        return false;
    }
    return true;
}

static bool resolve(void) {
    if (sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG) < 0)
        final_printf("[pinlock] sceSysmoduleLoadModule(IME_DIALOG) fehlgeschlagen\n");
    int hc = load_lib("libSceCommonDialog.sprx");
    int hi = load_lib("libSceImeDialog.sprx");
    int hu = load_lib("libSceUserService.sprx");
    if (hc < 0 || hi < 0 || hu < 0) return false;
    return sym(hc, "sceCommonDialogInitialize", &p_common_init) &&
           sym(hu, "sceUserServiceInitialize", &p_user_init) &&
           sym(hu, "sceUserServiceGetInitialUser", &p_get_user) &&
           sym(hi, "sceImeDialogInit", &p_ime_init) &&
           sym(hi, "sceImeDialogGetStatus", &p_ime_status) &&
           sym(hi, "sceImeDialogGetResult", &p_ime_result) &&
           sym(hi, "sceImeDialogTerm", &p_ime_term);
}

static void install_hooks(void) {
    if (g_hooked) return;
    Detour_Construct(&d_common_init, DetourMode_x64);
    Detour_DetourFunction(&d_common_init, (uint64_t)p_common_init, (void *)common_init_hook);
    Detour_Construct(&d_user_init, DetourMode_x64);
    Detour_DetourFunction(&d_user_init, (uint64_t)p_user_init, (void *)user_init_hook);
    g_hooked = true;
}

static void to_utf16(wc16 *dst, size_t cap, const char *src) {
    // UTF-8 -> UTF-16 (nur BMP, reicht für Umlaute)
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)src;
    while (*s && o + 1 < cap) {
        uint32_t c = *s++;
        if (c >= 0xE0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
        else if (c >= 0xC0 && s[0]) { c = ((c & 0x1F) << 6) | (s[0] & 0x3F); s += 1; }
        dst[o++] = (wc16)c;
    }
    dst[o] = 0;
}

static void kill_game(const char *msg) {
    final_printf("[pinlock] beende Spiel: %s\n", msg);
    NotifyStatic(TEX_ICON_SYSTEM, msg);
    sceKernelUsleep(1500 * 1000);
    kill(getpid(), SIGKILL);
    for (;;) sceKernelUsleep(1000 * 1000);
}

// Zeigt die Systemtastatur und liefert die Eingabe. false = abgebrochen/Fehler.
static bool ask_pin(int32_t user, const char *title, char *out, size_t cap) {
    static wc16 buf[PIN_MAX + 1];
    static wc16 wtitle[96];
    static wc16 wplace[32];
    memset(buf, 0, sizeof buf);
    to_utf16(wtitle, 96, title);
    to_utf16(wplace, 32, "PIN");

    OrbisImeDialogSetting p;
    memset(&p, 0, sizeof p);
    p.userId = (uint32_t)user;
    p.type = ORBIS_TYPE_NUMBER;
    p.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    p.option = 0x4;  // SCE_IME_OPTION_PASSWORD: Eingabe verdeckt
    p.maxTextLength = PIN_MAX;
    p.inputTextBuffer = (wchar_t *)buf;
    p.posx = 960.0f;
    p.posy = 540.0f;
    p.horizontalAlignment = ORBIS_H_CENTER;
    p.verticalAlignment = ORBIS_V_CENTER;
    p.placeholder = (const wchar_t *)wplace;
    p.title = (const wchar_t *)wtitle;

    int32_t r = p_ime_init(&p, NULL);
    if (r < 0) {
        final_printf("[pinlock] sceImeDialogInit: 0x%08x\n", r);
        return false;
    }
    while (p_ime_status() == ORBIS_DIALOG_STATUS_RUNNING) sceKernelUsleep(50 * 1000);

    OrbisDialogResult res;
    memset(&res, 0, sizeof res);
    p_ime_result(&res);
    p_ime_term();
    if (res.endstatus != ORBIS_DIALOG_OK) return false;

    size_t i = 0;
    for (; i + 1 < cap && i < PIN_MAX && buf[i]; i++) out[i] = (buf[i] < 128) ? (char)buf[i] : '?';
    out[i] = 0;
    return true;
}

// --- Einstieg ----------------------------------------------------------------

int32_t attr_public plugin_load(int32_t argc, const char *argv[]) {
    final_printf("[pinlock] Plugin %s geladen\n", g_pluginName);

    struct proc_info pi;
    if (sys_sdk_proc_info(&pi) != 0) {
        final_printf("[pinlock] keine Prozessinfo\n");
        return 0;
    }

    static pl_config cfg;  // groß, nicht auf den Stack
    if (!pl_config_load(&cfg, PINLOCK_CONFIG)) return 0;
    if (!pl_is_locked(&cfg, pi.titleid)) return 0;

    final_printf("[pinlock] %s ist gesperrt\n", pi.titleid);
    if (!pl_has_pin(&cfg)) {
        // Gesperrt, aber keine PIN gesetzt: lieber nicht starten als offen lassen.
        kill_game("PinLock: Keine PIN eingerichtet. Bitte PinLock-App öffnen.");
    }

    pl_state st;
    pl_state_load(&st, PINLOCK_STATE);
    int64_t now = (int64_t)time(NULL);
    if (st.until > now) {
        char msg[128];
        int min = (int)((st.until - now + 59) / 60);
        snprintf(msg, sizeof msg, "PinLock: Zu viele Fehlversuche. Noch %d Min. gesperrt.", min);
        kill_game(msg);
    }

    if (!resolve()) kill_game("PinLock: Systemtastatur nicht verfügbar.");
    install_hooks();

    p_common_init();
    p_user_init(NULL);
    int32_t user = -1;
    p_get_user(&user);

    const char *name = pi.titleid;
    for (int i = 0; i < cfg.n_titles; i++)
        if (!strcasecmp(cfg.titles[i].id, pi.titleid) && cfg.titles[i].name[0]) name = cfg.titles[i].name;

    for (;;) {
        char title[128];
        int left = cfg.tries - st.fails;
        if (left < 1) left = 1;
        if (st.fails == 0) snprintf(title, sizeof title, "%s ist gesperrt - PIN eingeben", name);
        else snprintf(title, sizeof title, "Falsche PIN - noch %d Versuch%s", left, left == 1 ? "" : "e");

        char pin[PIN_MAX + 1];
        if (!ask_pin(user, title, pin, sizeof pin)) kill_game("PinLock: Abgebrochen.");

        if (pl_check_pin(&cfg, pin)) {
            st.fails = 0;
            st.until = 0;
            pl_state_save(&st, PINLOCK_STATE);
            final_printf("[pinlock] PIN korrekt\n");
            return 0;
        }

        st.fails++;
        if (st.fails >= cfg.tries) {
            st.fails = 0;
            st.until = cfg.lockout_min > 0 ? (int64_t)time(NULL) + cfg.lockout_min * 60 : 0;
            pl_state_save(&st, PINLOCK_STATE);
            kill_game("PinLock: Falsche PIN.");
        }
        pl_state_save(&st, PINLOCK_STATE);
    }
}

int32_t attr_public plugin_unload(int32_t argc, const char *argv[]) { return 0; }

s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }

s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
