// Systemzugriffe, die es nur auf der PS4 gibt (GoldHEN).
#pragma once

#include <string>

namespace pk {

// Hebt die Sandbox auf (GoldHEN-SDK-Aufruf). PC: immer true.
bool jailbreak();
// Pfad im Dateisystem der Konsole. PC: mit Präfix aus PK_ROOT (Testdaten).
std::string sys_path(const std::string &p);
// Startet ein installiertes Spiel/eine App (sceSystemServiceLaunchApp).
// Rückgabe 0 = gestartet, sonst Fehlercode. PC: nur Log.
int launch_app(const std::string &title_id);

}  // namespace pk
