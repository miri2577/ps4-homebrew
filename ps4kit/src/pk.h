// ps4kit - kleine Plattformschicht für PS4-Homebrew (OpenOrbis) mit PC-Testvariante.
//
// Zwei Implementierungen:
//   ps4/platform_ps4.cpp   Piglet (GLES2), DualShock 4, Systemtastatur
//   host/platform_host.cpp SDL2 + GLES2, Tastatur als Controller
//
// Koordinaten der Oberfläche sind immer 1920x1080 ("logische Pixel").
#pragma once

#include <cstdint>
#include <string>

namespace pk {

constexpr int SCREEN_W = 1920;
constexpr int SCREEN_H = 1080;

enum Button : uint32_t {
    BTN_UP = 1u << 0,
    BTN_DOWN = 1u << 1,
    BTN_LEFT = 1u << 2,
    BTN_RIGHT = 1u << 3,
    BTN_CROSS = 1u << 4,     // Bestätigen
    BTN_CIRCLE = 1u << 5,    // Zurück
    BTN_TRIANGLE = 1u << 6,
    BTN_SQUARE = 1u << 7,
    BTN_L1 = 1u << 8,
    BTN_R1 = 1u << 9,
    BTN_L2 = 1u << 10,
    BTN_R2 = 1u << 11,
    BTN_OPTIONS = 1u << 12,
};

struct AppInfo {
    const char *name;      // für Log-Zeilen
    const char *data_dir;  // z. B. "/data/hiflix" (PS4) - auf dem PC unter ~/.local/share/<name>
};

// Startet Grafik, Controller und Log. false = keine Grafik möglich.
bool init(const AppInfo &info);
void shutdown();

// Eingabe für diesen Frame lesen. Liefert die gedrückt gehaltenen Tasten.
uint32_t poll();
// true, wenn die App beendet werden soll (PC: Fenster geschlossen).
bool should_quit();

// Bild zeigen, auf 60 fps begrenzt.
void present();

double now();  // Sekunden, monoton
int64_t unix_time();
void log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Shader nach Namen der PS4-Systemshader ("swordfish/vpBasic.vert" ...).
unsigned load_program(const char *vertex, const char *fragment);
// Größe des echten Bildpuffers (PS4: 1920x1080, PC: Fenstergröße).
void framebuffer_size(int &w, int &h);

std::string asset_path(const std::string &rel);  // gebündelte Dateien
std::string data_path(const std::string &rel);   // beschreibbarer App-Ordner

bool read_file(const std::string &path, std::string &out);
bool write_file(const std::string &path, const std::string &data);  // atomar
bool file_exists(const std::string &path);
bool make_dirs(const std::string &path);

// Systemtastatur. Blockiert, ruft redraw() jeden Frame auf (muss zeichnen +
// present()). Rückgabe: 1 bestätigt, 0 abgebrochen, -1 nicht verfügbar.
enum KeyboardKind { KB_TEXT, KB_NUMBER, KB_URL, KB_MAIL };
int keyboard(const std::string &title, std::string &text, KeyboardKind kind, bool password, int max_len,
             void (*redraw)(void *), void *ctx);

// Software-Zeichenweg: Bildpuffer SCREEN_W x SCREEN_H, Pixel 0xAARRGGBB.
// nullptr = GPU-Weg (Piglet/GLES). Die PS4-Fassung nimmt den Software-Weg,
// wenn Piglet fehlt (Emulator) oder die Datei <data_dir>/software-render
// existiert; die PC-Fassung mit PK_SOFT=1.
uint32_t *soft_framebuffer();

// Tonausgabe: Stereo, 16 Bit, 48 kHz. audio_write blockiert, bis Platz ist.
constexpr int AUDIO_RATE = 48000;
bool audio_open();
void audio_write(const int16_t *frames, int count);
double audio_latency();  // Sekunden, die noch in der Ausgabe stecken
void audio_close();

// Benachrichtigung oben rechts (PS4-Systembenachrichtigung, PC: Log).
void notify(const std::string &text);

}  // namespace pk
