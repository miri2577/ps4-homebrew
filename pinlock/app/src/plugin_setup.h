// Richtet das PinLock-Plugin in GoldHEN ein: kopiert pinlock.prx nach
// /data/GoldHEN/plugins und trägt es in plugins.ini unter [default] ein.
#pragma once

#include <string>

struct PluginStatus {
    bool prx_present = false;  // Datei liegt im GoldHEN-Ordner
    bool prx_current = false;  // ... und entspricht der mitgelieferten Version
    bool ini_entry = false;    // in plugins.ini unter [default] eingetragen
    bool goldhen_dir = false;  // /data/GoldHEN existiert
    bool ready() const { return prx_present && prx_current && ini_entry; }
};

PluginStatus plugin_status();
// Liefert eine Fehlermeldung oder "" bei Erfolg.
std::string plugin_install();
std::string plugin_remove();

// Für Tests: Text von plugins.ini mit/ohne Eintrag (ohne Dateizugriff).
std::string ini_with_entry(const std::string &ini, const std::string &line);
std::string ini_without_entry(const std::string &ini, const std::string &line);
bool ini_has_entry(const std::string &ini, const std::string &line);
