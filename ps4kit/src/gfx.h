// 2D-Renderer auf GLES2 mit den PS4-Systemshadern.
//
// Auf der PS4 gibt es nur vorkompilierte Shader. Benutzt werden genau zwei, die
// auf echter Hardware erprobt sind:
//   swordfish/fpSolidColor.frag   Farbe = fillColor
//   swordfish/fpAlphaTexture.frag Farbe = Textur * alpha
// Text wird darum als RGBA-Textur je Farbe gezeichnet (siehe font.cpp).
// Positionen sind vec4: perspektivische Vierecke (Coverflow) gehen über w.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gfx {

struct Color {
    float r = 1, g = 1, b = 1, a = 1;
    Color with_alpha(float m) const { return Color{r, g, b, a * m}; }
};
Color rgb(uint32_t hex, float alpha = 1.0f);
Color mix(const Color &a, const Color &b, float t);

struct Texture {
    unsigned id = 0;
    int w = 0, h = 0;
    bool valid() const { return id != 0; }
};

Texture texture_create(int w, int h, const uint8_t *rgba, bool smooth = true);
void texture_update(Texture &t, int w, int h, const uint8_t *rgba);
void texture_free(Texture &t);
// Hochlade-Verfahren für texture_update (Piglet lädt große Texturen langsam):
// 0 = glTexSubImage2D, 1 = glTexImage2D jedes Mal neu, 2 = SubImage als BGRA (Daten sind dann BGRA)
void set_upload_mode(int mode);

// Ein Eckpunkt in Bildschirmkoordinaten. w > 1 = weiter weg (Perspektive).
struct Point {
    float x, y, w;
};

bool init();
// Ganzer Bildschirm als deckender senkrechter Verlauf (oben -> unten).
void fullscreen_gradient(const Color &top, const Color &bottom);
// true = Software-Zeichenweg (CPU): teure Effekte sparsamer einsetzen.
bool is_software();
void begin(const Color &clear);
void end();
int draw_calls();

void rect(float x, float y, float w, float h, const Color &c);
void rounded_rect(float x, float y, float w, float h, float r, const Color &c);
// Rahmen (Linienstärke t) mit runden Ecken.
void outline(float x, float y, float w, float h, float r, float t, const Color &c);

void image(const Texture &t, float x, float y, float w, float h, float alpha = 1.0f, float u0 = 0, float v0 = 0,
           float u1 = 1, float v1 = 1);
// Füllt das Feld, schneidet die Ränder des Bildes ab (wie CSS object-fit: cover).
void image_cover(const Texture &t, float x, float y, float w, float h, float alpha = 1.0f);
// Beliebiges Viereck (oben links, oben rechts, unten rechts, unten links).
void image_quad(const Texture &t, const Point p[4], float alpha = 1.0f, float v0 = 0, float v1 = 1);
void solid_quad(const Point p[4], const Color &c);

// Verlauf: Farbe c, Deckkraft von a0 nach a1 (vertikal oder horizontal).
void vfade(float x, float y, float w, float h, const Color &c, float a0, float a1);
void hfade(float x, float y, float w, float h, const Color &c, float a0, float a1);
void vfade_quad(const Point p[4], const Color &c, float a0, float a1);

// Zeichnen auf ein Rechteck beschränken (verschachtelbar).
void clip_push(float x, float y, float w, float h);
void clip_pop();

// Globale Deckkraft (verschachtelbar, multipliziert).
void opacity_push(float a);
void opacity_pop();

// intern für font.cpp
void textured_rect(unsigned tex, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                   float alpha);

}  // namespace gfx
