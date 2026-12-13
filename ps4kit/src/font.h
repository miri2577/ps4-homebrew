// Text mit stb_truetype. Glyphen landen bei Bedarf in einem Atlas; gezeichnet
// wird mit fpAlphaTexture über eine RGBA-Kopie des Atlas je Textfarbe.
#pragma once

#include "gfx.h"

#include <string>
#include <vector>

namespace font {

struct Font;

// Erste ladbare Datei gewinnt (TTF oder OTF).
Font *load(const std::vector<std::string> &candidates);

enum Align { LEFT, CENTER, RIGHT };

// y = Oberkante der Zeile. Liefert die Breite.
float draw(Font *f, float px, const std::string &utf8, float x, float y, const gfx::Color &c, Align a = LEFT);
float width(Font *f, float px, const std::string &utf8);
float line_height(Font *f, float px);

// Kürzt mit "…" auf max_w.
std::string ellipsize(Font *f, float px, const std::string &utf8, float max_w);
// Bricht an Leerzeichen um. Bei max_lines > 0 endet die letzte Zeile mit "…".
std::vector<std::string> wrap(Font *f, float px, const std::string &utf8, float max_w, int max_lines = 0);
// Gibt die Höhe zurück.
float draw_wrapped(Font *f, float px, const std::string &utf8, float x, float y, float max_w, const gfx::Color &c,
                   int max_lines = 0, float line_gap = 1.25f);

// UTF-8-Hilfen
uint32_t next_codepoint(const char *&p, const char *end);

}  // namespace font
