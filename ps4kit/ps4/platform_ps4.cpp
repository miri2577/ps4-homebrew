// PS4-Variante der Plattformschicht.
//
// Grafik über Piglet (Sonys GLES2 im System) mit vorkompilierten
// Systemshadern. Fehlt Piglet (Emulator wie shadPS4) oder liegt die Datei
// <data_dir>/software-render vor, zeichnet gfx auf der CPU und die Bilder
// gehen über sceVideoOut raus (wie bei OrbisMozi). Ablauf und Speicherwerte nach den OpenOrbis-Beispielen und
// erprobten Homebrew-Projekten (Stremio PS4 / Jellyfin PS4, FW 11.02).
#include "../src/gl.h"
#include "../src/osk.h"
#include "../src/pk.h"

#include <orbis/AudioOut.h>
#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Tabelle der vorkompilierten Shader in libScePrecompiledShaders.
struct PkPrecompiledShader {
    char *ident;
    unsigned char hash[16];
    uint64_t len;
    unsigned char *code;
};
extern "C" PkPrecompiledShader scePrecompiledShaderEntries[];

// FFmpeg & Co. starten Threads mit dem Standard-Stack - der ist auf der PS4
// klein. Jeder Thread ohne eigene Attribute bekommt 2 MB (ld --wrap).
extern "C" int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
extern "C" int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    if (attr) return __real_pthread_create(t, attr, fn, arg);
    pthread_attr_t own;
    pthread_attr_init(&own);
    pthread_attr_setstacksize(&own, 2 * 1024 * 1024);
    int rc = __real_pthread_create(t, &own, fn, arg);
    pthread_attr_destroy(&own);
    return rc;
}

namespace pk {

namespace {

std::string g_name = "app", g_data;
FILE *g_log = nullptr;
uint32_t g_last_buttons = 0;
pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
EGLDisplay g_display = EGL_NO_DISPLAY;
EGLSurface g_surface = EGL_NO_SURFACE;
EGLContext g_context = EGL_NO_CONTEXT;
int g_pad = -1;
int g_user = -1;
double g_last = 0;
std::map<std::string, PkPrecompiledShader *> g_shaders;

// Software-Weg: eigener Puffer im normalen Speicher (Mischen braucht Lesezugriffe,
// die auf dem Grafikspeicher langsam wären), pro Bild in einen VideoOut-Puffer kopiert.
constexpr int VO_BUFFERS = 2;
constexpr size_t VO_STRIDE = 0x800000;  // 8 MB je Puffer (1920x1080x4 passt)
std::vector<uint32_t> g_soft;
int g_video = -1;
OrbisKernelEqueue g_flip_queue;
void *g_vo_buf[VO_BUFFERS] = {};
int g_vo_back = 0;
int64_t g_flip_id = 0;

bool init_videoout() {
    log("VideoOut: öffnen");
    g_video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    if (g_video < 0) {
        log("sceVideoOutOpen 0x%08X", g_video);
        return false;
    }
    log("VideoOut: Handle %d", g_video);
    if (sceKernelCreateEqueue(&g_flip_queue, "pk flip") < 0) return false;
    sceVideoOutAddFlipEvent(g_flip_queue, g_video, nullptr);
    const size_t total = VO_STRIDE * VO_BUFFERS;
    off_t phys = 0;
    void *mem = nullptr;
    int rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), total, 0x200000, 3, &phys);
    if (rc < 0) {
        log("Direktspeicher für VideoOut 0x%08X", rc);
        return false;
    }
    log("VideoOut: %zu Bytes Direktspeicher bei 0x%llx", total, (unsigned long long)phys);
    rc = sceKernelMapDirectMemory(&mem, total, 0x33, 0, phys, 0x200000);
    if (rc < 0) {
        log("Direktspeicher abbilden 0x%08X", rc);
        return false;
    }
    log("VideoOut: abgebildet bei %p", mem);
    memset(mem, 0, total);
    for (int i = 0; i < VO_BUFFERS; i++) g_vo_buf[i] = (char *)mem + (size_t)i * VO_STRIDE;
    OrbisVideoOutBufferAttribute attr;
    memset(&attr, 0, sizeof attr);
    // 0x80000000 = A8R8G8B8 sRGB, Kachelung 1 = linear, Pitch in Pixeln
    sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, SCREEN_W, SCREEN_H, SCREEN_W);
    log("VideoOut: Puffer registrieren");
    rc = sceVideoOutRegisterBuffers(g_video, 0, g_vo_buf, VO_BUFFERS, &attr);
    if (rc < 0) {
        log("sceVideoOutRegisterBuffers 0x%08X", rc);
        return false;
    }
    sceVideoOutSetFlipRate(g_video, 0);  // 60 Hz
    g_soft.assign((size_t)SCREEN_W * SCREEN_H, 0xFF000000u);
    log("Software-Zeichenweg über VideoOut aktiv");
    return true;
}

void present_videoout() {
    memcpy(g_vo_buf[g_vo_back], g_soft.data(), g_soft.size() * 4);
    const int64_t id = ++g_flip_id;
    const int frc = sceVideoOutSubmitFlip(g_video, g_vo_back, ORBIS_VIDEO_OUT_FLIP_VSYNC, id);
    if (id <= 1 || frc < 0) {
        OrbisVideoOutFlipStatus fs;
        memset(&fs, 0, sizeof fs);
        sceVideoOutGetFlipStatus(g_video, &fs);
        log("Bild %lld: Flip 0x%08X, angezeigt %lld, Tasten 0x%X", (long long)id, frc, (long long)fs.flipArg, g_last_buttons);
    }
    // Warten, bis genau dieses Bild auf dem Schirm ist (gibt zugleich den Takt vor)
    for (int guard = 0; guard < 8; guard++) {
        OrbisVideoOutFlipStatus st;
        memset(&st, 0, sizeof st);
        sceVideoOutGetFlipStatus(g_video, &st);
        if (st.flipArg >= id) break;
        OrbisKernelEvent ev;
        int count = 0;
        OrbisKernelUseconds timeout = 50000;
        if (sceKernelWaitEqueue(g_flip_queue, &ev, 1, &count, &timeout) != 0) break;
    }
    g_vo_back = (g_vo_back + 1) % VO_BUFFERS;
}

GLuint load_binary(GLenum type, const char *name) {
    auto it = g_shaders.find(name);
    if (it == g_shaders.end()) {
        log("Systemshader %s fehlt", name);
        return 0;
    }
    GLuint sh = glCreateShader(type);
    glShaderBinary(1, &sh, 0, it->second->code, (GLsizei)it->second->len);
    if (glGetError() != GL_NO_ERROR) {
        log("glShaderBinary(%s) fehlgeschlagen", name);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool init_gpu() {
    const std::string lib = std::string("/") + sceKernelGetFsSandboxRandomWord() + "/common/lib/";
    int rc = 0;
    int gnm = (int)sceKernelLoadStartModule((lib + "libSceGnmDriver.sprx").c_str(), 0, nullptr, 0, nullptr, nullptr);
    log("GnmDriver 0x%08X", gnm);
    int piglet = (int)sceKernelLoadStartModule((lib + "libScePigletv2VSH.sprx").c_str(), 0, nullptr, 0, nullptr, &rc);
    int shaders =
        (int)sceKernelLoadStartModule((lib + "libScePrecompiledShaders.sprx").c_str(), 0, nullptr, 0, nullptr, &rc);
    log("Piglet 0x%08X, Shader 0x%08X", piglet, shaders);
    if (piglet < 0) return false;
    for (PkPrecompiledShader *e = scePrecompiledShaderEntries; e && e->ident; ++e) g_shaders[e->ident] = e;

    OrbisPglConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg;
    cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
    cfg.processOrder = 1;
    // Piglet reserviert das vorab als Direktspeicher - knapp halten, damit für
    // Videodekoder und Bildcache genug bleibt.
    cfg.systemSharedMemorySize = 128 * 1024 * 1024;
    cfg.videoSharedMemorySize = 256 * 1024 * 1024;
    cfg.maxMappedFlexibleMemory = 170 * 1024 * 1024;
    cfg.drawCommandBufferSize = 1 * 1024 * 1024;
    cfg.lcueResourceBufferSize = 1 * 1024 * 1024;
    cfg.dbgPosCmd_0x40 = SCREEN_W;
    cfg.dbgPosCmd_0x44 = SCREEN_H;
    cfg.unk_0x5C = 2;
    if (!scePigletSetConfigurationVSH(&cfg)) {
        log("scePigletSetConfigurationVSH fehlgeschlagen");
        return false;
    }
    g_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_display == EGL_NO_DISPLAY) {
        log("eglGetDisplay fehlgeschlagen 0x%X", eglGetError());
        return false;
    }
    EGLint major = 0, minor = 0;
    if (!eglInitialize(g_display, &major, &minor)) {
        log("eglInitialize fehlgeschlagen 0x%X", eglGetError());
        return false;
    }
    log("EGL %d.%d", major, minor);
    eglBindAPI(EGL_OPENGL_ES_API);
    eglSwapInterval(g_display, 0);  // mit VSync blockiert eglSwapBuffers auf Piglet
    const EGLint attribs[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE};
    EGLConfig config;
    EGLint n = 0;
    if (!eglChooseConfig(g_display, attribs, &config, 1, &n) || n < 1) {
        log("keine EGL-Konfiguration");
        return false;
    }
    static OrbisPglWindow window = {0, (khronos_uint32_t)SCREEN_W, (khronos_uint32_t)SCREEN_H};
    const EGLint wattr[] = {EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE};
    g_surface = eglCreateWindowSurface(g_display, config, &window, wattr);
    const EGLint cattr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    g_context = eglCreateContext(g_display, config, EGL_NO_CONTEXT, cattr);
    if (g_surface == EGL_NO_SURFACE || g_context == EGL_NO_CONTEXT ||
        !eglMakeCurrent(g_display, g_surface, g_surface, g_context)) {
        log("EGL-Fläche/Kontext fehlgeschlagen 0x%X", eglGetError());
        return false;
    }
    log("GL_VERSION=%s", (const char *)glGetString(GL_VERSION));
    return true;
}

// Mit Piglet-Rechten stürzt sceUserServiceInitialize ab, wenn UserService und
// Pad nicht vorher geladen sind.
void init_pad() {
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    OrbisUserServiceInitializeParams param;
    memset(&param, 0, sizeof param);
    param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    sceUserServiceInitialize(&param);
    g_user = ORBIS_USER_SERVICE_USER_ID_SYSTEM;
    sceUserServiceGetInitialUser(&g_user);
    scePadInit();
    g_pad = scePadOpen(g_user, 0, 0, nullptr);
    if (g_pad < 0) log("scePadOpen fehlgeschlagen 0x%08X", g_pad);
}

void to_utf16(const std::string &s, std::u16string &out) {
    out.clear();
    const char *p = s.data(), *e = p + s.size();
    while (p < e) {
        unsigned char c = (unsigned char)*p++;
        uint32_t cp = c;
        if (c >= 0xF0 && e - p >= 3) { cp = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
        else if (c >= 0xE0 && e - p >= 2) { cp = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
        else if (c >= 0xC0 && e - p >= 1) { cp = ((c & 31) << 6) | (p[0] & 63); p += 1; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += (char16_t)(0xD800 + (cp >> 10));
            out += (char16_t)(0xDC00 + (cp & 0x3FF));
        } else out += (char16_t)cp;
    }
}

std::string from_utf16(const char16_t *s) {
    std::string o;
    for (; *s; s++) {
        uint32_t cp = *s;
        if (cp >= 0xD800 && cp < 0xDC00 && s[1] >= 0xDC00 && s[1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[1] - 0xDC00);
            s++;
        }
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
    }
    return o;
}

}  // namespace

bool init(const AppInfo &info) {
    g_name = info.name;
    g_data = info.data_dir;
    if (g_data.back() != '/') g_data += '/';
    make_dirs(g_data);
    g_log = fopen((g_data + "log.txt").c_str(), "w");
#ifndef PK_APP_VERSION
#define PK_APP_VERSION "?"
#endif
    log("%s %s startet", info.name, PK_APP_VERSION);
    // Mit den Piglet-Rechten lädt das System diese Bibliotheken nicht von
    // selbst; ein Aufruf in eine nicht geladene Bibliothek stürzt ab.
    log("Module: System %d, VideoOut %d, AudioOut %d",
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE),
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VIDEO_OUT),
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT));
    init_pad();  // Reihenfolge wie im OpenOrbis-Beispiel: erst Eingabe, dann GPU
    const bool force_soft = file_exists(g_data + "software-render");
    if (force_soft) log("Software-Zeichenweg erzwungen (software-render)");
    if (force_soft || !init_gpu()) {
        if (!force_soft) log("Piglet nicht verfügbar - Software-Zeichenweg");
        if (!init_videoout()) return false;
    }
    // Ohne das bleibt der PS4-Startbildschirm über der App liegen: man sieht
    // die App nicht, und Systemdialoge (Tastatur) brechen sofort ab.
    log("Startbildschirm ausblenden 0x%08X", sceSystemServiceHideSplashScreen());
    g_last = now();
    return true;
}

void shutdown() {
    log("Beenden");
    if (g_log) fclose(g_log);
    g_log = nullptr;
    // Aus main() zurückkehren wertet das System als Absturz (CE-34878-0).
    // LoadExec("exit") ist der normale Weg zurück ins Hauptmenü.
    sceSystemServiceLoadExec("exit", nullptr);
    _exit(0);
}

uint32_t poll() {
    if (g_pad < 0) return 0;
    OrbisPadData d;
    memset(&d, 0, sizeof d);
    // "connected" nicht prüfen: shadPS4 meldet ohne echten Controller nicht
    // verbunden, liefert aber die Tastatur als Tasten.
    if (scePadReadState(g_pad, &d) != 0) return 0;
    if (!d.connected && d.buttons == 0 && d.leftStick.x == 0 && d.leftStick.y == 0) return 0;
    uint32_t b = d.buttons, held = 0;
    g_last_buttons = b;
    if (b & ORBIS_PAD_BUTTON_UP) held |= BTN_UP;
    if (b & ORBIS_PAD_BUTTON_DOWN) held |= BTN_DOWN;
    if (b & ORBIS_PAD_BUTTON_LEFT) held |= BTN_LEFT;
    if (b & ORBIS_PAD_BUTTON_RIGHT) held |= BTN_RIGHT;
    if (b & ORBIS_PAD_BUTTON_CROSS) held |= BTN_CROSS;
    if (b & ORBIS_PAD_BUTTON_CIRCLE) held |= BTN_CIRCLE;
    if (b & ORBIS_PAD_BUTTON_TRIANGLE) held |= BTN_TRIANGLE;
    if (b & ORBIS_PAD_BUTTON_SQUARE) held |= BTN_SQUARE;
    if (b & ORBIS_PAD_BUTTON_L1) held |= BTN_L1;
    if (b & ORBIS_PAD_BUTTON_R1) held |= BTN_R1;
    if (b & ORBIS_PAD_BUTTON_L2) held |= BTN_L2;
    if (b & ORBIS_PAD_BUTTON_R2) held |= BTN_R2;
    if (b & ORBIS_PAD_BUTTON_OPTIONS) held |= BTN_OPTIONS;
    // Linker Stick wie Steuerkreuz
    // Stick nur auswerten, wenn er Werte liefert (0,0 = keine Daten, nicht "ganz links oben")
    if (d.leftStick.x == 0 && d.leftStick.y == 0) return held;
    int sx = (int)d.leftStick.x - 128, sy = (int)d.leftStick.y - 128;
    if (sx < -64) held |= BTN_LEFT;
    if (sx > 64) held |= BTN_RIGHT;
    if (sy < -64) held |= BTN_UP;
    if (sy > 64) held |= BTN_DOWN;
    return held;
}

bool should_quit() { return false; }

void present() {
    if (!g_soft.empty()) {  // Software-Weg: VSync über VideoOut-Flip
        present_videoout();
        g_last = now();
        return;
    }
    eglSwapBuffers(g_display, g_surface);
    double el = now() - g_last;
    if (el < 1.0 / 60) sceKernelUsleep((uint32_t)((1.0 / 60 - el) * 1e6));
    g_last = now();
}

double now() { return sceKernelGetProcessTime() / 1e6; }

int64_t unix_time() {
    OrbisKernelTimeval tv;
    if (sceKernelGettimeofday(&tv) != 0) return 0;
    return (int64_t)tv.tv_sec;
}

void log(const char *fmt, ...) {
    static char buf[2048];
    pthread_mutex_lock(&g_log_mutex);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    printf("[%s] %s\n", g_name.c_str(), buf);
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
    pthread_mutex_unlock(&g_log_mutex);
}

unsigned load_program(const char *vertex, const char *fragment) {
    GLuint vs = load_binary(GL_VERTEX_SHADER, vertex);
    GLuint fs = load_binary(GL_FRAGMENT_SHADER, fragment);
    if (!vs || !fs) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        log("Programm %s + %s nicht linkbar", vertex, fragment);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

void framebuffer_size(int &w, int &h) {
    w = SCREEN_W;
    h = SCREEN_H;
}

uint32_t *soft_framebuffer() { return g_soft.empty() ? nullptr : g_soft.data(); }

std::string asset_path(const std::string &rel) { return "/app0/assets/" + rel; }
std::string data_path(const std::string &rel) { return g_data + rel; }

bool read_file(const std::string &path, std::string &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    std::string buf(65536, '\0');
    size_t n;
    while ((n = fread(&buf[0], 1, buf.size(), f)) > 0) out.append(buf.data(), n);
    fclose(f);
    return true;
}

bool write_file(const std::string &path, const std::string &data) {
    std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (fclose(f) == 0) && ok;
    if (!ok) return false;
    ::remove(path.c_str());  // rename überschreibt auf der PS4 nicht in jedem Fall
    return rename(tmp.c_str(), path.c_str()) == 0;
}

bool file_exists(const std::string &path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

bool make_dirs(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur += path[i];
        if (path[i] == '/' && cur.size() > 1) sceKernelMkdir(cur.c_str(), 0777);
    }
    sceKernelMkdir(path.c_str(), 0777);
    return file_exists(path);
}

int keyboard(const std::string &title, std::string &text, KeyboardKind kind, bool password, int max_len,
             void (*redraw)(void *), void *ctx) {
    // Der System-Dialog bricht auf der Slim (FW 14.00, GoldHEN) beim ersten Zeichen ab
    // (KbdTest: alle Varianten). Deshalb die eigene Tastatur; Datei "system-keyboard"
    // im Datenordner holt den System-Dialog zum Testen zurück.
    if (!file_exists(g_data + "system-keyboard")) {
        (void)kind;
        (void)redraw;
        (void)ctx;
        if (max_len < 1) max_len = 1;
        return osk::run(title, text, password, max_len);
    }
    static bool loaded = false;
    if (!loaded) {
        // Ohne automatisches Nachladen (Piglet-Rechte) stürzt sceCommonDialogInitialize sonst ab
        int cd = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
        int ime = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
        int init = sceCommonDialogInitialize();
        log("Tastatur: CommonDialog %d, ImeDialog %d, Init 0x%08X", cd, ime, init);
        loaded = true;
    }
    if (max_len < 1) max_len = 1;
    if (max_len > 2048) max_len = 2048;
    std::u16string wtitle, winit;
    to_utf16(title, wtitle);
    to_utf16(text, winit);
    std::u16string buf(max_len + 1, u'\0');
    for (size_t i = 0; i < winit.size() && (int)i < max_len; i++) buf[i] = winit[i];

    OrbisImeDialogSetting p;
    memset(&p, 0, sizeof p);
    p.userId = (uint32_t)g_user;
    // Einstellungen wie Jellyfin-PS4 (läuft auf FW 13): Mail-Tastatur und
    // Standard-Tastatur mit Passwort-Option schlossen sich auf der Slim nach
    // dem ersten Zeichen; Passwörter daher mit Basic-Latin.
    (void)kind;
    p.type = kind == KB_NUMBER ? ORBIS_TYPE_NUMBER : password ? ORBIS_TYPE_BASIC_LATIN : ORBIS_TYPE_DEFAULT;
    p.supportedLanguages = 0;
    p.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    p.option = password ? 0x4 : 0;  // SCE_IME_OPTION_PASSWORD
    p.maxTextLength = (uint32_t)max_len;
    p.inputTextBuffer = (wchar_t *)&buf[0];
    p.posx = SCREEN_W / 2.0f;
    p.posy = SCREEN_H / 2.0f;
    p.horizontalAlignment = ORBIS_H_CENTER;
    p.verticalAlignment = ORBIS_V_CENTER;
    p.title = (const wchar_t *)wtitle.c_str();
    int rc = sceImeDialogInit(&p, nullptr);
    log("Tastatur: Init 0x%08X (Benutzer %d, Typ %d, max %d)", rc, (int)p.userId, (int)p.type, max_len);
    if (rc < 0) {
        log("sceImeDialogInit 0x%08X", rc);
        return -1;
    }
    // Auf der Konsole meldet der Dialog direkt nach Init noch nicht "läuft";
    // erst "beendet" (STOPPED) heißt fertig. Ohne das schloss er sich sofort wieder.
    int last = -1, waited = 0;
    for (;;) {
        int st = sceImeDialogGetStatus();
        if (st != last) log("Tastatur: Status %d", st);
        last = st;
        if (st == ORBIS_DIALOG_STATUS_STOPPED) break;
        if (st != ORBIS_DIALOG_STATUS_RUNNING && ++waited > 300) break;  // ~5 s ohne Start
        if (redraw) redraw(ctx);
        else sceKernelUsleep(16000);
    }
    OrbisDialogResult res;
    memset(&res, 0, sizeof res);
    sceImeDialogGetResult(&res);
    log("Tastatur: Ergebnis %d", (int)res.endstatus);
    sceImeDialogTerm();
    if (res.endstatus != ORBIS_DIALOG_OK) return 0;
    text = from_utf16(buf.c_str());
    return 1;
}

// --- Ton ---------------------------------------------------------------------
namespace {
constexpr int GRAIN = 1024;  // Stereo-Frames je sceAudioOutOutput
int g_audio = -1;
int16_t g_grain[GRAIN * 2];
int g_fill = 0;
}  // namespace

bool audio_open() {
    if (g_audio >= 0) return true;
    sceAudioOutInit();  // Fehler = schon initialisiert
    g_audio = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, GRAIN, AUDIO_RATE,
                              ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (g_audio < 0) {
        log("sceAudioOutOpen 0x%08X", g_audio);
        g_audio = -1;
        return false;
    }
    g_fill = 0;
    return true;
}

void audio_write(const int16_t *frames, int count) {
    if (g_audio < 0) return;
    while (count > 0) {
        int take = GRAIN - g_fill;
        if (take > count) take = count;
        memcpy(g_grain + g_fill * 2, frames, (size_t)take * 4);
        g_fill += take;
        frames += take * 2;
        count -= take;
        if (g_fill == GRAIN) {
            sceAudioOutOutput(g_audio, g_grain);  // blockiert bis zum nächsten Block
            g_fill = 0;
        }
    }
}

double audio_latency() { return (2.0 * GRAIN + g_fill) / AUDIO_RATE; }

void audio_close() {
    if (g_audio >= 0) {
        sceAudioOutOutput(g_audio, nullptr);  // leeren
        sceAudioOutClose(g_audio);
    }
    g_audio = -1;
}

void notify(const std::string &text) {
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof req);
    req.type = NotificationRequest;
    req.useIconImageUri = 1;
    req.targetId = -1;
    strncpy(req.message, text.c_str(), sizeof req.message - 1);
    strncpy(req.iconUri, "cxml://psnotification/tex_icon_system", sizeof req.iconUri - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

}  // namespace pk
