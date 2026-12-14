// PC-Variante der Plattformschicht: SDL2-Fenster mit GLES2-Kontext.
//
// Tasten: Pfeile, Enter = Kreuz, Backspace/Esc = Kreis, T = Dreieck,
// S = Quadrat, Q/E = L1/R1, 1/3 = L2/R2, O = Options.
//
// Testhilfen über Umgebungsvariablen:
//   PK_KEYS="r r 500 x"   Tasten nacheinander (u d l r x o t s L R O), Zahl = ms warten,
//                         "q" = beenden, "text:abc" = Tastatureingabe für den nächsten Dialog
//   PK_SHOT=datei.ppm     Bildschirmfoto bei jedem "p" in PK_KEYS (fortlaufend nummeriert)
//   PK_HIDDEN=1           Fenster nicht zeigen (SDL_VIDEODRIVER=offscreen geht auch)
//   PK_SIZE=1280x720      Fenstergröße
#include "../src/gl.h"
#include "../src/osk.h"
#include "../src/pk.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace pk {

namespace {

SDL_Window *g_win = nullptr;
SDL_GLContext g_gl = nullptr;
// Software-Zeichenweg (PK_SOFT=1): Bildpuffer + SDL-Renderer statt GL
std::vector<uint32_t> g_soft;
SDL_Renderer *g_ren = nullptr;
SDL_Texture *g_soft_tex = nullptr;
std::string g_data, g_name = "app", g_assets;
FILE *g_log = nullptr;
bool g_quit = false;
double g_last = 0;
uint32_t g_held = 0;

// Skript
struct Step {
    enum { KEY, WAIT, SHOT, QUIT, TEXT } kind;
    uint32_t button = 0;
    int ms = 0;
    std::string text;
};
std::deque<Step> g_script;
double g_wait_until = 0;
uint32_t g_pulse = 0;      // Taste aus dem Skript, für einen Frame gedrückt
int g_pulse_frames = 0;
std::deque<std::string> g_script_text;
int g_shot_no = 0;
bool g_shot_pending = false;

uint32_t button_for(const std::string &t) {
    if (t == "u") return BTN_UP;
    if (t == "d") return BTN_DOWN;
    if (t == "l") return BTN_LEFT;
    if (t == "r") return BTN_RIGHT;
    if (t == "x") return BTN_CROSS;
    if (t == "o") return BTN_CIRCLE;
    if (t == "t") return BTN_TRIANGLE;
    if (t == "s") return BTN_SQUARE;
    if (t == "L") return BTN_L1;
    if (t == "R") return BTN_R1;
    if (t == "L2") return BTN_L2;
    if (t == "R2") return BTN_R2;
    if (t == "O") return BTN_OPTIONS;
    return 0;
}

void parse_script(const char *s) {
    std::string tok;
    auto flush = [&]() {
        if (tok.empty()) return;
        Step st{};
        if (tok == "q") st.kind = Step::QUIT;
        else if (tok == "p") st.kind = Step::SHOT;
        else if (tok.rfind("text:", 0) == 0) {
            st.kind = Step::TEXT;
            st.text = tok.substr(5);
        } else if (isdigit((unsigned char)tok[0])) {
            st.kind = Step::WAIT;
            st.ms = atoi(tok.c_str());
        } else {
            st.kind = Step::KEY;
            st.button = button_for(tok);
        }
        g_script.push_back(st);
        tok.clear();
    };
    for (; *s; s++) {
        if (*s == ' ') flush();
        else tok += *s;
    }
    flush();
}

void save_shot() {
    const char *base = getenv("PK_SHOT");
    if (!base) return;
    char path[512];
    if (!g_soft.empty()) {  // Software-Weg: Puffer direkt schreiben
        snprintf(path, sizeof path, "%s.%02d.ppm", base, g_shot_no++);
        FILE *f = fopen(path, "wb");
        if (!f) return;
        fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
        for (uint32_t c : g_soft) {
            unsigned char rgb[3] = {(unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c};
            fwrite(rgb, 1, 3, f);
        }
        fclose(f);
        log("Bildschirmfoto %s", path);
        return;
    }
    int w, h;
    SDL_GL_GetDrawableSize(g_win, &w, &h);
    std::string px((size_t)w * h * 4, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, &px[0]);
    snprintf(path, sizeof path, "%s.%02d.ppm", base, g_shot_no++);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++) fwrite(&px[((size_t)y * w + x) * 4], 1, 3, f);
    fclose(f);
    log("Bildschirmfoto %s", path);
}

void run_script() {
    if (g_pulse_frames > 0 && --g_pulse_frames == 0) g_pulse = 0;
    if (g_pulse_frames > 0) return;
    double t = now();
    while (!g_script.empty() && t >= g_wait_until) {
        Step st = g_script.front();
        g_script.pop_front();
        switch (st.kind) {
        case Step::WAIT: g_wait_until = t + st.ms / 1000.0; return;
        case Step::KEY:
            g_pulse = st.button;
            g_pulse_frames = 2;
            g_wait_until = t + 0.12;  // kurze Pause wie ein Mensch
            return;
        case Step::SHOT: g_shot_pending = true; return;
        case Step::QUIT: g_quit = true; return;
        case Step::TEXT: g_script_text.push_back(st.text); break;
        }
    }
}

uint32_t keys_to_buttons(const Uint8 *k) {
    uint32_t b = 0;
    if (k[SDL_SCANCODE_UP]) b |= BTN_UP;
    if (k[SDL_SCANCODE_DOWN]) b |= BTN_DOWN;
    if (k[SDL_SCANCODE_LEFT]) b |= BTN_LEFT;
    if (k[SDL_SCANCODE_RIGHT]) b |= BTN_RIGHT;
    if (k[SDL_SCANCODE_RETURN]) b |= BTN_CROSS;
    if (k[SDL_SCANCODE_BACKSPACE] || k[SDL_SCANCODE_ESCAPE]) b |= BTN_CIRCLE;
    if (k[SDL_SCANCODE_T]) b |= BTN_TRIANGLE;
    if (k[SDL_SCANCODE_S]) b |= BTN_SQUARE;
    if (k[SDL_SCANCODE_Q]) b |= BTN_L1;
    if (k[SDL_SCANCODE_E]) b |= BTN_R1;
    if (k[SDL_SCANCODE_1]) b |= BTN_L2;
    if (k[SDL_SCANCODE_3]) b |= BTN_R2;
    if (k[SDL_SCANCODE_O]) b |= BTN_OPTIONS;
    return b;
}

const char *VS =
    "attribute vec4 aPos; attribute vec2 aUV; varying vec2 vUV;\n"
    "uniform mat4 uMMatrix; uniform mat4 uVPMatrix;\n"
    "void main() { vUV = aUV; gl_Position = uVPMatrix * uMMatrix * aPos; }\n";
const char *FS_SOLID =
    "precision mediump float; uniform vec4 fillColor;\n"
    "void main() { gl_FragColor = fillColor; }\n";
const char *FS_TEX =
    "precision mediump float; varying vec2 vUV; uniform sampler2D texture; uniform float alpha;\n"
    "void main() { vec4 c = texture2D(texture, vUV); gl_FragColor = vec4(c.rgb, c.a * alpha); }\n";

GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[1024];
        glGetShaderInfoLog(s, sizeof buf, nullptr, buf);
        log("Shader-Fehler: %s", buf);
    }
    return s;
}

}  // namespace

bool init(const AppInfo &info) {
    g_name = info.name;
    const char *home = getenv("HOME");
    const char *data = getenv("PK_DATA");
    std::string base = info.data_dir;
    size_t slash = base.find_last_of('/');
    g_data = data ? std::string(data) : std::string(home ? home : ".") + "/.local/share/ps4kit" +
                                            base.substr(slash == std::string::npos ? 0 : slash);
    if (g_data.back() != '/') g_data += '/';
    make_dirs(g_data);
    g_log = fopen((g_data + "log.txt").c_str(), "w");
    const char *assets = getenv("PK_ASSETS");
    g_assets = assets ? assets : "assets";
    if (g_assets.back() != '/') g_assets += '/';

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        log("SDL_Init: %s", SDL_GetError());
        return false;
    }
    const bool soft = getenv("PK_SOFT") && atoi(getenv("PK_SOFT")) != 0;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    int w = 1280, h = 720;
    if (const char *sz = getenv("PK_SIZE")) sscanf(sz, "%dx%d", &w, &h);
    Uint32 flags = (soft ? 0 : SDL_WINDOW_OPENGL) | SDL_WINDOW_RESIZABLE;
    if (getenv("PK_HIDDEN")) flags |= SDL_WINDOW_HIDDEN;
    g_win = SDL_CreateWindow(info.name, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags);
    if (!g_win) {
        log("Fenster: %s", SDL_GetError());
        return false;
    }
    if (soft) {
        g_soft.assign((size_t)SCREEN_W * SCREEN_H, 0xFF000000u);
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
        if (g_ren) g_soft_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                  SCREEN_W, SCREEN_H);
        if (!g_ren || !g_soft_tex) {
            log("SDL-Renderer: %s", SDL_GetError());
            return false;
        }
        log("%s gestartet (PC, Software-Zeichenweg)", info.name);
        if (const char *s = getenv("PK_KEYS")) parse_script(s);
        g_last = now();
        return true;
    }
    g_gl = SDL_GL_CreateContext(g_win);
    if (!g_gl) {
        log("GL-Kontext: %s", SDL_GetError());
        return false;
    }
    SDL_GL_SetSwapInterval(getenv("PK_HIDDEN") ? 0 : 1);
    log("%s gestartet (PC), GL: %s", info.name, (const char *)glGetString(GL_VERSION));
    if (const char *s = getenv("PK_KEYS")) parse_script(s);
    g_last = now();
    return true;
}

void shutdown() {
    if (g_soft_tex) SDL_DestroyTexture(g_soft_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_gl) SDL_GL_DeleteContext(g_gl);
    if (g_win) SDL_DestroyWindow(g_win);
    SDL_Quit();
    if (g_log) fclose(g_log);
}

uint32_t poll() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) g_quit = true;
    }
    run_script();
    g_held = keys_to_buttons(SDL_GetKeyboardState(nullptr)) | g_pulse;
    return g_held;
}

bool should_quit() { return g_quit; }

void present() {
    // PK_PERF=1: mittlere Arbeitszeit je Bild (ohne Warten) ins Log
    static double perf_sum = 0, perf_max = 0;
    static int perf_n = 0;
    if (getenv("PK_PERF")) {
        double work = (now() - g_last) * 1000;
        perf_sum += work;
        perf_max = std::max(perf_max, work);
        if (++perf_n == 120) {
            log("Leistung: %.1f ms je Bild im Mittel, max %.1f ms", perf_sum / perf_n, perf_max);
            perf_sum = perf_max = 0;
            perf_n = 0;
        }
    }
    if (g_shot_pending) {
        save_shot();
        g_shot_pending = false;
    }
    if (g_ren) {
        SDL_UpdateTexture(g_soft_tex, nullptr, g_soft.data(), SCREEN_W * 4);
        SDL_RenderCopy(g_ren, g_soft_tex, nullptr, nullptr);
        SDL_RenderPresent(g_ren);
    } else {
        SDL_GL_SwapWindow(g_win);
    }
    double el = now() - g_last;
    if (el < 1.0 / 60) SDL_Delay((Uint32)((1.0 / 60 - el) * 1000));
    g_last = now();
}

double now() { return SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }

int64_t unix_time() { return (int64_t)time(nullptr); }

void log(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[%s] %s\n", g_name.c_str(), buf);
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
}

unsigned load_program(const char *vertex, const char *fragment) {
    (void)vertex;
    const char *fs = strstr(fragment, "SolidColor") ? FS_SOLID : FS_TEX;
    GLuint p = glCreateProgram();
    GLuint v = compile(GL_VERTEX_SHADER, VS), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aUV");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        log("Programm %s nicht linkbar", fragment);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

void framebuffer_size(int &w, int &h) {
    if (g_ren) {
        w = SCREEN_W;
        h = SCREEN_H;
        return;
    }
    SDL_GL_GetDrawableSize(g_win, &w, &h);
}

uint32_t *soft_framebuffer() { return g_soft.empty() ? nullptr : g_soft.data(); }

std::string asset_path(const std::string &rel) { return g_assets + rel; }
std::string data_path(const std::string &rel) { return g_data + rel; }

bool read_file(const std::string &path, std::string &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

bool write_file(const std::string &path, const std::string &data) {
    std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (fclose(f) == 0) && ok;
    return ok && rename(tmp.c_str(), path.c_str()) == 0;
}

bool file_exists(const std::string &path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

bool make_dirs(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur += path[i];
        if (path[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0777);
    }
    mkdir(path.c_str(), 0777);
    return file_exists(path);
}

int keyboard(const std::string &title, std::string &text, KeyboardKind kind, bool password, int max_len,
             void (*redraw)(void *), void *ctx) {
    (void)kind;
    (void)password;
    if (!g_script_text.empty()) {  // Testskript
        text = g_script_text.front();
        g_script_text.pop_front();
        log("Tastatur '%s' -> (Skript)", title.c_str());
        return 1;
    }
    if (getenv("PK_OSK")) return osk::run(title, text, password, max_len);  // Tastatur wie auf der PS4
    // Einfacher Dialog: Eingabe in der Fensterzeile, Enter = OK, Esc = Abbruch.
    std::string buf = text;
    SDL_StartTextInput();
    int result = -2;
    while (result == -2 && !g_quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) g_quit = true;
            else if (e.type == SDL_TEXTINPUT && (int)buf.size() < max_len) buf += e.text.text;
            else if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_RETURN) result = 1;
                else if (e.key.keysym.sym == SDLK_ESCAPE) result = 0;
                else if (e.key.keysym.sym == SDLK_BACKSPACE && !buf.empty()) {
                    while (!buf.empty() && ((unsigned char)buf.back() & 0xC0) == 0x80) buf.pop_back();
                    if (!buf.empty()) buf.pop_back();
                }
            }
        }
        std::string shown = password ? std::string(buf.size(), '*') : buf;
        SDL_SetWindowTitle(g_win, (title + ": " + shown + "_").c_str());
        if (redraw) redraw(ctx);
        else SDL_Delay(16);
    }
    SDL_StopTextInput();
    SDL_SetWindowTitle(g_win, g_name.c_str());
    if (result == 1) text = buf;
    return result == 1 ? 1 : 0;
}

void notify(const std::string &text) { log("Benachrichtigung: %s", text.c_str()); }

// --- Ton (SDL-Warteschlange; PK_MUTE=1 = stumm, aber im Echtzeittakt) ---------
namespace {
SDL_AudioDeviceID g_audio = 0;
bool g_mute_clock = false;
double g_mute_until = 0;  // virtuelle Ausgabe beim Stummschalten
}  // namespace

bool audio_open() {
    if (g_audio || g_mute_clock) return true;
    if (getenv("PK_MUTE") || SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        g_mute_clock = true;  // ohne Gerät: so tun, als liefe der Ton in Echtzeit
        g_mute_until = now();
        return true;
    }
    SDL_AudioSpec want{}, have{};
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    g_audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!g_audio) {
        g_mute_clock = true;
        g_mute_until = now();
        return true;
    }
    SDL_PauseAudioDevice(g_audio, 0);
    return true;
}

void audio_write(const int16_t *frames, int count) {
    if (g_mute_clock) {
        double t = now();
        if (g_mute_until < t) g_mute_until = t;
        g_mute_until += count / (double)AUDIO_RATE;
        while (g_mute_until - now() > 0.08) SDL_Delay(5);
        return;
    }
    if (!g_audio) return;
    SDL_QueueAudio(g_audio, frames, (Uint32)count * 4);
    while (SDL_GetQueuedAudioSize(g_audio) > (Uint32)(AUDIO_RATE * 4 / 10)) SDL_Delay(5);
}

double audio_latency() {
    if (g_mute_clock) {
        double l = g_mute_until - now();
        return l > 0 ? l : 0;
    }
    return g_audio ? SDL_GetQueuedAudioSize(g_audio) / (double)(AUDIO_RATE * 4) : 0;
}

void audio_close() {
    if (g_audio) SDL_CloseAudioDevice(g_audio);
    g_audio = 0;
    g_mute_clock = false;
}

}  // namespace pk
