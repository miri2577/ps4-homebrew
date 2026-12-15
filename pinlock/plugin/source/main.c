// PinLock - GoldHEN-Plugin
//
// Wird von GoldHEN in jedes Spiel geladen ([default] in plugins.ini). Steht die
// Title-ID in /data/pinlock/config.ini unter [locked], zeigt das Plugin vor dem
// Spielstart einen eigenen Ziffernblock (pinpad.c) über dem abgedunkelten
// Titelbild. Bei falscher PIN oder Abbruch wird das Spiel beendet.
//
// Die Systemtastatur geht auf der Slim mit GoldHEN nicht (bricht beim ersten
// Zeichen ab). Bibliotheken werden zur Laufzeit geladen (sceKernelDlsym).
// Spiele, die UserService/Pad danach selbst initialisieren, bekommen per Hook
// "0" statt "bereits initialisiert".

#include "plugin_common.h"
#include "Common.h"
#include "pinlock_config.h"
#include "pinpad.h"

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

typedef int32_t (*fn_void)(void);
typedef int32_t (*fn_user_init)(void *);
typedef int32_t (*fn_get_user)(int32_t *);

static fn_user_init p_user_init;
static fn_get_user p_get_user;
static fn_void p_pad_init;

static Detour d_user_init = {DetourMode_x64};
static Detour d_pad_init = {DetourMode_x64};
static bool g_hooked;

// --- Hooks: Doppelte Initialisierung durch das Spiel ist kein Fehler ---------

static int32_t user_init_hook(void *p) {
    int32_t r = Detour_Stub(&d_user_init, fn_user_init, p);
    return r < 0 ? 0 : r;
}

static int32_t pad_init_hook(void) {
    int32_t r = Detour_Stub(&d_pad_init, fn_void);
    return r < 0 ? 0 : r;
}

// --- Hilfsfunktionen ---------------------------------------------------------

static bool resolve(void) {
    int hu = (int)sceKernelLoadStartModule(SYS_LIB "libSceUserService.sprx", 0, NULL, 0, NULL, NULL);
    if (hu < 0) {
        pl_log("UserService nicht ladbar 0x%08x", hu);
        return false;
    }
    if (sceKernelDlsym(hu, "sceUserServiceInitialize", (void **)&p_user_init) != 0 ||
        sceKernelDlsym(hu, "sceUserServiceGetInitialUser", (void **)&p_get_user) != 0) {
        pl_log("UserService-Symbole fehlen");
        return false;
    }
    p_pad_init = (fn_void)pinpad_pad_init_addr();
    return p_pad_init != NULL;
}

static void install_hooks(void) {
    if (g_hooked) return;
    Detour_Construct(&d_user_init, DetourMode_x64);
    Detour_DetourFunction(&d_user_init, (uint64_t)p_user_init, (void *)user_init_hook);
    Detour_Construct(&d_pad_init, DetourMode_x64);
    Detour_DetourFunction(&d_pad_init, (uint64_t)p_pad_init, (void *)pad_init_hook);
    g_hooked = true;
}

static void kill_game(const char *msg) {
    pinpad_close();
    pl_log("beende Spiel: %s", msg);
    NotifyStatic(TEX_ICON_SYSTEM, msg);
    sceKernelUsleep(1500 * 1000);
    kill(getpid(), SIGKILL);
    for (;;) sceKernelUsleep(1000 * 1000);
}

// --- Einstieg ----------------------------------------------------------------

// Die eigentliche Arbeit läuft in einem eigenen Thread: GoldHEN ruft
// plugin_load mit kleinem, nicht auf 16 Byte ausgerichtetem Stapel auf
// (SSE-Befehle stürzen dort mit SIGBUS ab).
static void *pin_worker(void *arg);

__attribute__((force_align_arg_pointer)) int32_t attr_public plugin_load(int32_t argc, const char *argv[]) {
    final_printf("[pinlock] Plugin %s geladen\n", g_pluginName);
    OrbisPthreadAttr attr;
    OrbisPthread tid;
    scePthreadAttrInit(&attr);
    scePthreadAttrSetstacksize(&attr, 1024 * 1024);
    int rc = scePthreadCreate(&tid, &attr, pin_worker, NULL, "pinlock");
    scePthreadAttrDestroy(&attr);
    if (rc != 0) {
        final_printf("[pinlock] Thread nicht startbar: 0x%08x\n", rc);
        return 0;
    }
    scePthreadJoin(tid, NULL);
    return 0;
}

static void *pin_worker(void *arg) {
    (void)arg;

    struct proc_info pi;
    if (sys_sdk_proc_info(&pi) != 0) {
        final_printf("[pinlock] keine Prozessinfo\n");
        return NULL;
    }

    static pl_config cfg;  // groß, nicht auf den Stack
    if (!pl_config_load(&cfg, PINLOCK_CONFIG)) return NULL;
    if (!pl_is_locked(&cfg, pi.titleid)) return NULL;

    pl_log("%s ist gesperrt, frage PIN ab", pi.titleid);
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

    if (!resolve()) kill_game("PinLock: PIN-Abfrage nicht verfügbar.");
    install_hooks();

    p_user_init(NULL);
    int32_t user = -1;
    p_get_user(&user);

    const char *name = pi.titleid;
    for (int i = 0; i < cfg.n_titles; i++)
        if (!strcasecmp(cfg.titles[i].id, pi.titleid) && cfg.titles[i].name[0]) name = cfg.titles[i].name;

    for (;;) {
        char line2[96];
        int left = cfg.tries - st.fails;
        if (left < 1) left = 1;
        if (st.fails == 0) snprintf(line2, sizeof line2, "ist gesperrt \xE2\x80\x93 PIN eingeben");
        else snprintf(line2, sizeof line2, "Falsche PIN \xE2\x80\x93 noch %d Versuch%s", left, left == 1 ? "" : "e");

        char pin[PIN_MAX + 1];
        int r = pinpad_ask(user, pi.titleid, name, line2, st.fails > 0, pin, PIN_MAX);
        if (r < 0) kill_game("PinLock: PIN-Abfrage nicht verfügbar.");
        if (r == 0) kill_game("PinLock: Abgebrochen.");

        if (pl_check_pin(&cfg, pin)) {
            st.fails = 0;
            st.until = 0;
            pl_state_save(&st, PINLOCK_STATE);
            pinpad_close();
            pl_log("%s: PIN korrekt", pi.titleid);
            return NULL;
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
