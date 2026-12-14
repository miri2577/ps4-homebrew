#pragma once
// Eigene Bildschirmtastatur (zeichnet selbst, braucht keinen System-Dialog).
#include "pk.h"

#include <string>

namespace osk {
// 1 = bestätigt (text geändert), 0 = abgebrochen
int run(const std::string &title, std::string &text, bool password, int max_len);
}
