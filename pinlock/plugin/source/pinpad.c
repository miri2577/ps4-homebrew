// PinLock-Plugin: Ziffernblock, selbst gezeichnet.
//
// Die Systemtastatur (sceImeDialog) bricht auf der Slim mit GoldHEN beim ersten
// Zeichen ab. Deshalb öffnet das Plugin vor dem Spielstart selbst einen
// VideoOut-Ausgang, zeichnet in Software (lineare Puffer) ein schwebendes
// Fenster über das abgedunkelte Titelbild des Spiels und liest den Controller.
// Danach wird alles wieder freigegeben, damit das Spiel VideoOut, Pad und
// Direktspeicher wie gewohnt bekommt. Aussehen wie ps4kit/src/pinpad.cpp.

#include "pinpad.h"

#include "plugin_common.h"

#include <fcntl.h>
#include <math.h>
#include <orbis/_types/pad.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STBTT_assert(x) ((void)0)
#define STBI_ASSERT(x) ((void)0)
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_THREAD_LOCALS  // TLS in nachgeladenen PRX bringt die Spiele zum Absturz
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

// Schrift ins Plugin eingebettet (Inter SemiBold, OFL)
__asm__(".section .rodata\n.balign 16\n.global pl_font_data\n.hidden pl_font_data\npl_font_data:\n.incbin \"" PL_FONT
        "\"\n.global pl_font_end\n.hidden pl_font_end\npl_font_end:\n.previous\n");
extern const unsigned char pl_font_data[], pl_font_end[];

#define W 1920
#define H 1080
#define SYS_LIB "/system/common/lib/"
#ifndef PL_APPMETA
#define PL_APPMETA "/user/appmeta"
#endif

// --- Protokoll (per FTP lesbar) ------------------------------------------------

void pl_log(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    int fd = open("/data/pinlock/plugin.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        write(fd, line, (size_t)n);
        close(fd);
    }
    final_printf("[pinlock] %.*s", n, line);
}

// --- Systembibliotheken zur Laufzeit -----------------------------------------

typedef int32_t (*fn_vo_open)(int32_t, int32_t, int32_t, const void *);
typedef int32_t (*fn_vo_close)(int32_t);
typedef void (*fn_vo_attr)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*fn_vo_register)(int32_t, int32_t, void *const *, int32_t, const void *);
typedef int32_t (*fn_vo_flip)(int32_t, int32_t, uint32_t, int64_t);
typedef int32_t (*fn_vo_status)(int32_t, void *);
typedef int32_t (*fn_vo_rate)(int32_t, int32_t);
typedef int32_t (*fn_pad_init)(void);
typedef int32_t (*fn_pad_open)(int32_t, int32_t, int32_t, void *);
typedef int32_t (*fn_pad_read)(int32_t, OrbisPadData *);
typedef int32_t (*fn_pad_close)(int32_t);
typedef int32_t (*fn_hide_splash)(void);

static fn_vo_open vo_open;
static fn_vo_close vo_close;
static fn_vo_attr vo_attr;
static fn_vo_register vo_register;
static fn_vo_flip vo_flip;
static fn_vo_status vo_status;
static fn_vo_rate vo_rate;
static fn_pad_init pad_init;
static fn_pad_open pad_open;
static fn_pad_read pad_read;
static fn_pad_close pad_close;
static fn_hide_splash hide_splash;

static int load(const char *name) {
    char path[128];
    snprintf(path, sizeof path, SYS_LIB "%s", name);
    int h = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
    if (h < 0) pl_log("%s nicht ladbar: 0x%08x", name, h);
    return h;
}

static bool get(int h, const char *name, void *out) {
    if (h < 0 || sceKernelDlsym(h, name, (void **)out) != 0 || !*(void **)out) {
        pl_log("Symbol fehlt: %s", name);
        return false;
    }
    return true;
}

static bool resolve(void) {
    static int done = 0;
    if (done) return done > 0;
    int hv = load("libSceVideoOut.sprx");
    int hp = load("libScePad.sprx");
    int hs = load("libSceSystemService.sprx");
    bool ok = get(hv, "sceVideoOutOpen", &vo_open) && get(hv, "sceVideoOutClose", &vo_close) &&
              get(hv, "sceVideoOutSetBufferAttribute", &vo_attr) &&
              get(hv, "sceVideoOutRegisterBuffers", &vo_register) && get(hv, "sceVideoOutSubmitFlip", &vo_flip) &&
              get(hv, "sceVideoOutGetFlipStatus", &vo_status) && get(hv, "sceVideoOutSetFlipRate", &vo_rate) &&
              get(hp, "scePadInit", &pad_init) && get(hp, "scePadOpen", &pad_open) &&
              get(hp, "scePadReadState", &pad_read) && get(hp, "scePadClose", &pad_close);
    get(hs, "sceSystemServiceHideSplashScreen", &hide_splash);  // optional
    done = ok ? 1 : -1;
    return ok;
}

void *pinpad_pad_init_addr(void) { return resolve() ? (void *)pad_init : NULL; }

// --- Zeichnen ------------------------------------------------------------------

static uint32_t *g_bg;    // abgedunkeltes Titelbild
static uint32_t *g_back;  // Arbeitsbild
static stbtt_fontinfo g_font;

static inline uint32_t blend(uint32_t d, uint32_t rgb, int a) {  // a 0..255
    if (a <= 0) return d;
    if (a >= 255) return 0xFF000000u | rgb;
    int ia = 255 - a;
    uint32_t r = (((rgb >> 16) & 255) * a + ((d >> 16) & 255) * ia) / 255;
    uint32_t g = (((rgb >> 8) & 255) * a + ((d >> 8) & 255) * ia) / 255;
    uint32_t b = ((rgb & 255) * a + (d & 255) * ia) / 255;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

// Abgerundetes Rechteck (gefüllt, mit weicher Kante). alpha 0..255.
static void rrect(float x, float y, float w, float h, float r, uint32_t rgb, int alpha) {
    int x0 = (int)floorf(x), y0 = (int)floorf(y), x1 = (int)ceilf(x + w), y1 = (int)ceilf(y + h);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int py = y0; py < y1; py++) {
        float cy = py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float cx = px + 0.5f;
            // Abstand zur abgerundeten Box (negativ = innen)
            float qx = fabsf(cx - (x + w / 2)) - (w / 2 - r), qy = fabsf(cy - (y + h / 2)) - (h / 2 - r);
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float d = sqrtf(ox * ox + oy * oy) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - r;
            float cov = 0.5f - d;
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            uint32_t *p = &g_back[py * W + px];
            *p = blend(*p, rgb, (int)(alpha * cov));
        }
    }
}

// Rahmen (Ring) einer abgerundeten Box, Stärke t.
static void rframe(float x, float y, float w, float h, float r, float t, uint32_t rgb, int alpha) {
    int x0 = (int)floorf(x) - 1, y0 = (int)floorf(y) - 1, x1 = (int)ceilf(x + w) + 1, y1 = (int)ceilf(y + h) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int py = y0; py < y1; py++) {
        float cy = py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float cx = px + 0.5f;
            float qx = fabsf(cx - (x + w / 2)) - (w / 2 - r), qy = fabsf(cy - (y + h / 2)) - (h / 2 - r);
            float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            float d = sqrtf(ox * ox + oy * oy) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - r;
            float cov = t / 2 + 0.5f - fabsf(d + t / 2);
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            uint32_t *p = &g_back[py * W + px];
            *p = blend(*p, rgb, (int)(alpha * cov));
        }
    }
}

// Linie mit runden Enden (für das ✕-Symbol)
static void line(float ax, float ay, float bx, float by, float t, uint32_t rgb, int alpha) {
    int x0 = (int)fminf(ax, bx) - (int)t - 1, x1 = (int)fmaxf(ax, bx) + (int)t + 2;
    int y0 = (int)fminf(ay, by) - (int)t - 1, y1 = (int)fmaxf(ay, by) + (int)t + 2;
    float vx = bx - ax, vy = by - ay, len2 = vx * vx + vy * vy;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            if (px < 0 || py < 0 || px >= W || py >= H) continue;
            float cx = px + 0.5f - ax, cy = py + 0.5f - ay;
            float k = len2 > 0 ? (cx * vx + cy * vy) / len2 : 0;
            if (k < 0) k = 0;
            if (k > 1) k = 1;
            float dx = cx - k * vx, dy = cy - k * vy;
            float cov = t / 2 + 0.5f - sqrtf(dx * dx + dy * dy);
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            uint32_t *p = &g_back[py * W + px];
            *p = blend(*p, rgb, (int)(alpha * cov));
        }
}

static uint32_t next_cp(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char *)p;
    return c;
}

static float text_width(float px, const char *s) {
    float scale = stbtt_ScaleForMappingEmToPixels(&g_font, px);
    float w = 0;
    while (*s) {
        uint32_t c = next_cp(&s);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&g_font, (int)c, &adv, &lsb);
        w += adv * scale;
        if (*s) {
            const char *t = s;
            w += stbtt_GetCodepointKernAdvance(&g_font, (int)c, (int)next_cp(&t)) * scale;
        }
    }
    return w;
}

// Text zeichnen; y = obere Kante der Zeile, align 0 links, 1 Mitte
static void text(float px, const char *s, float x, float y, int align, uint32_t rgb, int alpha) {
    float scale = stbtt_ScaleForMappingEmToPixels(&g_font, px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&g_font, &asc, &desc, &gap);
    if (align == 1) x -= text_width(px, s) / 2;
    float base = y + roundf(asc * scale);
    while (*s) {
        uint32_t c = next_cp(&s);
        int adv, lsb, gw, gh, gx, gy;
        stbtt_GetCodepointHMetrics(&g_font, (int)c, &adv, &lsb);
        unsigned char *bm = stbtt_GetCodepointBitmapSubpixel(&g_font, scale, scale, x - floorf(x), 0, (int)c, &gw,
                                                             &gh, &gx, &gy);
        if (bm) {
            int ox = (int)floorf(x) + gx, oy = (int)base + gy;
            for (int j = 0; j < gh; j++)
                for (int i = 0; i < gw; i++) {
                    int X = ox + i, Y = oy + j;
                    if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
                    int a = bm[j * gw + i] * alpha / 255;
                    uint32_t *p = &g_back[Y * W + X];
                    *p = blend(*p, rgb, a);
                }
            stbtt_FreeBitmap(bm, NULL);
        }
        x += adv * scale;
        if (*s) {
            const char *t = s;
            x += stbtt_GetCodepointKernAdvance(&g_font, (int)c, (int)next_cp(&t)) * scale;
        }
    }
}

static void lock_icon(float cx, float cy, float s, uint32_t rgb) {
    float bw = s * 0.78f, bh = s * 0.58f;
    rframe(cx - s * 0.27f, cy - s * 0.52f, s * 0.54f, s * 0.62f, s * 0.27f, s * 0.11f, rgb, 255);
    rrect(cx - bw / 2, cy - s * 0.12f, bw, bh, s * 0.1f, rgb, 255);
}

// --- Hintergrund -------------------------------------------------------------------

static unsigned char *read_all(const char *path, int *len) {
    int fd = open(path, O_RDONLY, 0);
    if (fd < 0) return NULL;
    off_t n = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    unsigned char *buf = n > 0 && n < 32 * 1024 * 1024 ? malloc((size_t)n) : NULL;
    if (buf && read(fd, buf, (size_t)n) != n) {
        free(buf);
        buf = NULL;
    }
    close(fd);
    *len = (int)n;
    return buf;
}

#define SW 120  // kleines Zwischenbild
#define SH 68

// Titelbild laden, stark weichzeichnen (verkleinern + vergrößern) und abdunkeln.
static void make_background(const char *titleid) {
    static float small[SH][SW][3];
    bool have = false;
    const char *names[] = {"pic0.png", "pic1.png"};
    for (int k = 0; k < 2 && !have; k++) {
        char path[96];
        snprintf(path, sizeof path, PL_APPMETA "/%s/%s", titleid, names[k]);
        int len = 0;
        unsigned char *file = read_all(path, &len);
        if (!file) continue;
        int iw, ih, ch;
        unsigned char *img = stbi_load_from_memory(file, len, &iw, &ih, &ch, 3);
        free(file);
        if (!img) continue;
        for (int y = 0; y < SH; y++)
            for (int x = 0; x < SW; x++) {
                // Mittelwert über den Block
                int ax = x * iw / SW, bx = (x + 1) * iw / SW, ay = y * ih / SH, by = (y + 1) * ih / SH;
                float s[3] = {0, 0, 0};
                int n = 0;
                for (int yy = ay; yy < by; yy += 2)
                    for (int xx = ax; xx < bx; xx += 2) {
                        const unsigned char *p = img + ((size_t)yy * iw + xx) * 3;
                        s[0] += p[0], s[1] += p[1], s[2] += p[2];
                        n++;
                    }
                for (int c = 0; c < 3; c++) small[y][x][c] = n ? s[c] / n : 0;
            }
        stbi_image_free(img);
        have = true;
    }
    for (int y = 0; y < H; y++) {
        float fy = (y + 0.5f) * SH / H - 0.5f;
        int y0 = (int)floorf(fy);
        float ty = fy - y0;
        int ya = y0 < 0 ? 0 : y0, yb = y0 + 1 >= SH ? SH - 1 : y0 + 1;
        for (int x = 0; x < W; x++) {
            uint32_t r, g, b;
            if (have) {
                float fx = (x + 0.5f) * SW / W - 0.5f;
                int x0 = (int)floorf(fx);
                float tx = fx - x0;
                int xa = x0 < 0 ? 0 : x0, xb = x0 + 1 >= SW ? SW - 1 : x0 + 1;
                float c[3];
                for (int i = 0; i < 3; i++) {
                    float top = small[ya][xa][i] * (1 - tx) + small[ya][xb][i] * tx;
                    float bot = small[yb][xa][i] * (1 - tx) + small[yb][xb][i] * tx;
                    c[i] = top * (1 - ty) + bot * ty;
                }
                // abdunkeln und leicht ins Blaue ziehen
                r = (uint32_t)(c[0] * 0.32f + 0 * 0.68f);
                g = (uint32_t)(c[1] * 0.32f + 5 * 0.68f);
                b = (uint32_t)(c[2] * 0.32f + 20 * 0.68f);
            } else {  // PS4-Blau als Verlauf
                float k = (float)y / H;
                r = (uint32_t)(10 * (1 - k) + 4 * k);
                g = (uint32_t)(59 * (1 - k) + 24 * k);
                b = (uint32_t)(140 * (1 - k) + 56 * k);
            }
            g_bg[y * W + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

// --- Fenster -------------------------------------------------------------------------

#define KEY_W 150.0f
#define KEY_H 100.0f
#define GAP 16.0f
#define PAD 39.0f
#define WIN_W (3 * KEY_W + 2 * GAP + 2 * PAD)
#define WIN_H (40 + 50 + 42 + 50 + 76 + 4 * KEY_H + 3 * GAP + 40)

static const char *LABEL[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "\xE2\x86\x90", "0", "OK"};

static void draw(const char *name, const char *line2, bool warn, const char *pin, int max_len, int sel) {
    memcpy(g_back, g_bg, (size_t)W * H * 4);
    const float wx = (W - WIN_W) / 2, wy = (H - WIN_H) / 2 - 20;
    for (int i = 1; i <= 4; i++)
        rrect(wx - i * 6, wy - i * 6 + 14, WIN_W + i * 12, WIN_H + i * 12, 28 + i * 6, 0x000000, 18);
    rrect(wx, wy, WIN_W, WIN_H, 28, 0x122140, 247);
    rframe(wx, wy, WIN_W, WIN_H, 28, 2, 0xFFFFFF, 46);
    float y = wy + 40;
    lock_icon(wx + WIN_W / 2, y + 18, 36, 0xB8C4D8);
    y += 50;
    char shown[96];
    snprintf(shown, sizeof shown, "%s", name);
    while (text_width(30, shown) > WIN_W - 60 && strlen(shown) > 4) {  // kürzen
        size_t n = strlen(shown);
        do n--; while (n > 0 && ((unsigned char)shown[n] & 0xC0) == 0x80);
        strcpy(shown + n, "\xE2\x80\xA6");
    }
    text(30, shown, wx + WIN_W / 2, y, 1, 0xFFFFFF, 255);
    y += 42;
    text(24, line2, wx + WIN_W / 2, y, 1, warn ? 0xFF8A80 : 0xB8C4D8, 255);
    y += 50;
    int len = (int)strlen(pin);
    int slots = len < 4 ? 4 : len + (len < max_len ? 1 : 0);
    if (slots > max_len) slots = max_len;
    const float D = 26, DG = 22;
    float dx = wx + (WIN_W - (slots * D + (slots - 1) * DG)) / 2;
    for (int i = 0; i < slots; i++) {
        float cx = dx + i * (D + DG);
        if (i < len) rrect(cx, y, D, D, D / 2, 0xFFFFFF, 255);
        else rframe(cx, y, D, D, D / 2, 2.5f, 0xFFFFFF, 115);
    }
    y += D + 50;
    for (int i = 0; i < 12; i++) {
        float kx = wx + PAD + (i % 3) * (KEY_W + GAP), ky = y + (i / 3) * (KEY_H + GAP);
        bool foc = i == sel;
        if (foc) rrect(kx, ky, KEY_W, KEY_H, 14, 0xF0F0F0, 240);
        else if (i == 11) rrect(kx, ky, KEY_W, KEY_H, 14, 0x2E70D1, 230);
        else rrect(kx, ky, KEY_W, KEY_H, 14, 0xFFFFFF, 26);
        if (foc) rframe(kx - 4, ky - 4, KEY_W + 8, KEY_H + 8, 18, 3, 0xFFFFFF, 220);
        float px = (i < 9 || i == 10) ? 46 : 36;
        text(px, LABEL[i], kx + KEY_W / 2, ky + (KEY_H - px * 1.21f) / 2, 1, foc ? 0x0D295A : 0xFFFFFF, 255);
    }
    // Tastenhinweise unten rechts
    float hx = W - 96, hy = H - 92;
    const char *hint_text[3] = {"Abbrechen", "Löschen", "Eingeben"};
    for (int k = 0; k < 3; k++) {
        float tw = text_width(28, hint_text[k]);
        text(28, hint_text[k], hx - tw, hy - 17, 0, 0xB8C4D8, 255);
        float cx = hx - tw - 30, cy = hy;
        rframe(cx - 17, cy - 17, 34, 34, 17, 2.5f, 0xB8C4D8, 255);
        if (k == 0) rframe(cx - 8, cy - 8, 16, 16, 8, 2.5f, 0xB8C4D8, 255);
        else if (k == 1) rframe(cx - 8, cy - 8, 16, 16, 1, 2.5f, 0xB8C4D8, 255);
        else {
            line(cx - 7, cy - 7, cx + 7, cy + 7, 2.5f, 0xB8C4D8, 255);
            line(cx - 7, cy + 7, cx + 7, cy - 7, 2.5f, 0xB8C4D8, 255);
        }
        hx = cx - 17 - 40;
    }
}

// --- Ablauf ---------------------------------------------------------------------------

typedef struct {
    uint32_t held, prev;
    double next_rep[16];
} Keys;

static double now_s(void) { return sceKernelGetProcessTime() / 1e6; }

// Taste gedrückt (mit Wiederholung bei Richtungen)
static bool hit(Keys *k, uint32_t bit, int slot, bool repeat) {
    double t = now_s();
    if ((k->held & bit) && !(k->prev & bit)) {
        k->next_rep[slot] = t + 0.40;
        return true;
    }
    if (repeat && (k->held & bit) && t >= k->next_rep[slot]) {
        k->next_rep[slot] = t + 0.12;
        return true;
    }
    return false;
}

typedef struct {
    int video, pad;
    off_t phys;
    void *mem;
    size_t mem_size;
    void *buf[2];
    int back;
    int64_t flip_id;
} Out;

static Out g_out = {-1, -1};
static bool g_ready;

#define VO_STRIDE 0x800000

static bool out_open(int32_t user) {
    Out *o = &g_out;
    if (hide_splash) pl_log("Startbild ausblenden 0x%08x", hide_splash());
    o->video = vo_open(0xFF /*Systembenutzer*/, 0 /*Hauptausgang*/, 0, NULL);
    if (o->video < 0) {
        pl_log("sceVideoOutOpen 0x%08x", o->video);
        return false;
    }
    o->mem_size = VO_STRIDE * 2;
    int rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), o->mem_size, 0x200000, 3, &o->phys);
    if (rc < 0) {
        pl_log("Direktspeicher 0x%08x", rc);
        o->mem_size = 0;
        return false;
    }
    rc = sceKernelMapDirectMemory(&o->mem, o->mem_size, 0x33, 0, o->phys, 0x200000);
    if (rc < 0) {
        pl_log("Abbilden 0x%08x", rc);
        return false;
    }
    o->buf[0] = o->mem;
    o->buf[1] = (char *)o->mem + VO_STRIDE;
    uint8_t attr[0x40];
    memset(attr, 0, sizeof attr);
    vo_attr(attr, 0x80000000u, 1, 0, W, H, W);  // A8R8G8B8, linear
    rc = vo_register(o->video, 0, o->buf, 2, attr);
    if (rc < 0) {
        pl_log("RegisterBuffers 0x%08x", rc);
        return false;
    }
    vo_rate(o->video, 0);
    rc = pad_init();
    o->pad = pad_open(user, 0, 0, NULL);
    pl_log("Pad init 0x%08x, open %d (Benutzer %d)", rc, o->pad, user);
    return true;
}

static void out_close(void) {
    Out *o = &g_out;
    if (o->pad >= 0) pad_close(o->pad);
    if (o->video >= 0) vo_close(o->video);
    if (o->mem) sceKernelMunmap(o->mem, o->mem_size);
    if (o->mem_size) sceKernelReleaseDirectMemory(o->phys, o->mem_size);
    o->pad = o->video = -1;
    o->mem = NULL;
    o->mem_size = 0;
}

static void present(void) {
    Out *o = &g_out;
    memcpy(o->buf[o->back], g_back, (size_t)W * H * 4);
    int64_t id = ++o->flip_id;
    vo_flip(o->video, o->back, 1 /*VSYNC*/, id);
    for (int guard = 0; guard < 10; guard++) {
        struct { uint64_t count, process_time, tsc; int64_t flip_arg; uint64_t submit_tsc, r0; int32_t gc, flip_pending, cur; uint32_t r1; } st;
        memset(&st, 0, sizeof st);
        vo_status(o->video, &st);
        if (st.flip_arg >= id) break;
        sceKernelUsleep(4000);
    }
    o->back ^= 1;
}

int pinpad_ask(int32_t user, const char *titleid, const char *name, const char *line2, bool warn, char *out,
               int max_len) {
    if (!g_ready) {
        if (!resolve()) return -1;
        if (!stbtt_InitFont(&g_font, pl_font_data, stbtt_GetFontOffsetForIndex(pl_font_data, 0))) {
            pl_log("Schrift defekt");
            return -1;
        }
        g_bg = malloc((size_t)W * H * 4);
        g_back = malloc((size_t)W * H * 4);
        if (!g_bg || !g_back) return -1;
        make_background(titleid);
        if (!out_open(user)) {
            out_close();
            return -1;
        }
        g_ready = true;
    }
    char pin[16] = {0};
    int sel = 0, result = -1;
    Keys k;
    memset(&k, 0, sizeof k);
    // Erst loslassen: die Taste, die das Spiel gestartet hat, zählt nicht
    double start = now_s();
    bool dirty = true;
    while (result < 0) {
        OrbisPadData d;
        memset(&d, 0, sizeof d);
        k.prev = k.held;
        k.held = 0;
        if (g_out.pad >= 0 && pad_read(g_out.pad, &d) == 0) {
            k.held = d.buttons;
            if (d.leftStick.x < 40) k.held |= ORBIS_PAD_BUTTON_LEFT;
            if (d.leftStick.x > 215) k.held |= ORBIS_PAD_BUTTON_RIGHT;
            if (d.leftStick.y < 40) k.held |= ORBIS_PAD_BUTTON_UP;
            if (d.leftStick.y > 215) k.held |= ORBIS_PAD_BUTTON_DOWN;
        }
        if (now_s() - start < 0.3) k.prev = k.held;  // Anfangszustand übernehmen
        int r = sel / 3, c = sel % 3, len = (int)strlen(pin);
        int before = sel, before_len = len;
        if (hit(&k, ORBIS_PAD_BUTTON_UP, 0, true)) r = (r + 3) % 4;
        if (hit(&k, ORBIS_PAD_BUTTON_DOWN, 1, true)) r = (r + 1) % 4;
        if (hit(&k, ORBIS_PAD_BUTTON_LEFT, 2, true)) c = (c + 2) % 3;
        if (hit(&k, ORBIS_PAD_BUTTON_RIGHT, 3, true)) c = (c + 1) % 3;
        sel = r * 3 + c;
        if (hit(&k, ORBIS_PAD_BUTTON_CROSS, 4, false)) {
            if (sel < 9 || sel == 10) {
                if (len < max_len) pin[len++] = sel == 10 ? '0' : (char)('1' + sel);
                pin[len] = 0;
            } else if (sel == 9) {
                if (len > 0) pin[--len] = 0;
            } else if (len > 0) {
                result = 1;
            }
        }
        if (hit(&k, ORBIS_PAD_BUTTON_SQUARE, 5, true) && len > 0) pin[--len] = 0;
        if ((hit(&k, ORBIS_PAD_BUTTON_OPTIONS, 6, false) || hit(&k, ORBIS_PAD_BUTTON_R2, 7, false)) && len > 0)
            result = 1;
        if (hit(&k, ORBIS_PAD_BUTTON_CIRCLE, 8, false)) result = 0;
        if (dirty || sel != before || len != before_len) {
            draw(name, line2, warn, pin, max_len, sel);
            present();
            dirty = false;
        } else {
            sceKernelUsleep(16000);
        }
    }
    if (result == 1) {
        strcpy(out, pin);
        // Bestätigung sichtbar machen, dann schwarz übergeben
        memset(g_back, 0, (size_t)W * H * 4);
        present();
        present();
    }
    return result;
}

void pinpad_close(void) {
    out_close();
    free(g_bg);
    free(g_back);
    g_bg = g_back = NULL;
    g_ready = false;
}
