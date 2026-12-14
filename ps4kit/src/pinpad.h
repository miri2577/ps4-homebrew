#pragma once
// Kleiner Ziffernblock für PINs: schwebendes Fenster über der abgedunkelten
// Oberfläche. Das PinLock-Plugin zeichnet dasselbe Fenster selbst (pinlock/plugin).
#include "pk.h"

#include <string>

namespace pinpad {
// background(ctx) zeichnet die Oberfläche darunter (zwischen gfx::begin/end,
// ohne begin/end selbst). 1 = bestätigt, 0 = abgebrochen.
int run(const std::string &title, std::string &pin, int max_len, void (*background)(void *), void *ctx);
}
