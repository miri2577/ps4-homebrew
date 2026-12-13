// Systemzugriffe, die es nur auf der PS4 gibt (GoldHEN).
#pragma once

#include <string>

namespace pk {

// Hebt die Sandbox auf (GoldHEN-SDK-Aufruf). PC: immer true.
bool jailbreak();
// Pfad im Dateisystem der Konsole. PC: mit Präfix aus PK_ROOT (Testdaten).
std::string sys_path(const std::string &p);

}  // namespace pk
