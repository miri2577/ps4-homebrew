// Gestaltung im Stil der PS4-Oberfläche: dunkelblauer Verlauf mit Wellen,
// weiße Schrift, Fokus mit hellem Rahmen, Tastenhinweise unten rechts.
#pragma once

#include "font.h"
#include "gfx.h"

#include <string>
#include <utility>
#include <vector>

namespace theme {

// Farben
extern const gfx::Color BG_TOP, BG_BOTTOM, TEXT, TEXT_DIM, TEXT_FAINT, ACCENT, PANEL, PANEL_FOCUS, DANGER, OK;

struct Fonts {
    font::Font *regular = nullptr;
    font::Font *bold = nullptr;
};

// Lädt die Systemschrift der PS4 (SST), sonst die mitgelieferte Inter.
bool load(Fonts &out);
Fonts &fonts();

// Hintergrund mit langsam laufenden Wellen (t = Zeit in Sekunden).
void background(double t);
// Kopfzeile: Titel links, Uhrzeit rechts.
void header(const std::string &title, const std::string &subtitle = "");

// Leuchtender Fokusrahmen um ein Rechteck (pulsiert leicht).
void focus_frame(float x, float y, float w, float h, float radius, double t);

// Zeile einer Einstellungsliste. value = rechter Text.
void list_row(float x, float y, float w, float h, const std::string &label, const std::string &value, bool focused,
              double t, bool enabled = true);

// Tastenhinweise unten rechts: {"x", "Auswählen"}, {"o", "Zurück"} ...
// Symbole: x o t s (Kreuz, Kreis, Dreieck, Quadrat), "opt", "L1", "R1".
void hints(const std::vector<std::pair<std::string, std::string>> &items);
// Einzelnes Tastensymbol, liefert die Breite.
float button_icon(const std::string &which, float cx, float cy, float size, const gfx::Color &c);

// Meldung in der Bildmitte (Laden, Fehler).
void center_message(const std::string &title, const std::string &detail = "", bool spinner = false, double t = 0);
void spinner(float cx, float cy, float r, double t, const gfx::Color &c);

// Modaler Dialog mit Text und Schaltflächen. focused = gewählte Schaltfläche.
void dialog(const std::string &title, const std::string &text, const std::vector<std::string> &buttons, int focused,
            double t);

// Vorhängeschloss-Symbol (für gesperrte Kacheln).
void lock_icon(float cx, float cy, float size, const gfx::Color &c);

}  // namespace theme
