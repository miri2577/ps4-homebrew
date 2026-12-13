// Software-Zeichenweg für gfx: zeichnet auf der CPU in einen Bildpuffer
// (SCREEN_W x SCREEN_H, Pixel 0xAARRGGBB), den die Plattform ausgibt
// (PS4: sceVideoOut, PC: SDL). Wird benutzt, wenn Piglet fehlt (Emulator)
// oder erzwungen ist. Nur für gfx.cpp gedacht.
#pragma once

#include "gfx.h"

#include <cstdint>

namespace gfx {
namespace soft {

bool init(uint32_t *framebuffer, int w, int h);
void begin(const Color &clear);
void ensure_clear();
// Ganzer Bildschirm als senkrechter Verlauf (deckend; ersetzt das Löschen).
void gradient(const Color &top, const Color &bottom);

Texture texture_create(int w, int h, const uint8_t *rgba);
void texture_update(Texture &t, int w, int h, const uint8_t *rgba);
void texture_free(Texture &t);

// Farben sind fertig (Deckkraft schon eingerechnet).
void rect(float x, float y, float w, float h, const Color &c);
void rounded_rect(float x, float y, float w, float h, float r, const Color &c);
void outline(float x, float y, float w, float h, float r, float t, const Color &c);
void image(unsigned tex, float x, float y, float w, float h, float alpha, float u0, float v0, float u1, float v1);
void image_quad(unsigned tex, const Point p[4], float alpha, float v0, float v1);
void solid_quad(const Point p[4], const Color &c);
void fade_rect(float x, float y, float w, float h, const Color &c, float a0, float a1, bool vertical);
void fade_quad(const Point p[4], const Color &c, float a0, float a1);
void set_clip(bool on, int x, int y, int w, int h);

int draw_calls();

}  // namespace soft
}  // namespace gfx
