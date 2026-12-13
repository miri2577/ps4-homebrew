// Bilder aus dem Netz (TMDB): Plattencache in /data/hiflix/cache, Texturen mit
// Speicherbudget (am längsten nicht gezeigte fliegen zuerst raus).
#pragma once

#include "gfx.h"

#include <string>

namespace images {

struct Image {
    gfx::Texture tex;
    double loaded_at = 0;  // für Einblenden
    float alpha(double now) const {
        float a = (float)((now - loaded_at) / 0.25);
        return a < 0 ? 0 : a > 1 ? 1 : a;
    }
};

// TMDB-Bildpfad ("/abc.jpg") in voller URL, size z. B. "w342", "w780", "w1280".
std::string tmdb(const std::string &path, const char *size);

// Liefert das Bild, wenn es schon geladen ist, sonst nullptr und lädt im
// Hintergrund. max_w: beim Dekodieren auf diese Breite verkleinern.
const Image *get(const std::string &url, int max_w, bool urgent = true);

// Einmal pro Frame aufrufen (Budget durchsetzen).
void frame(double now);
void set_budget_mb(int mb);

}  // namespace images
