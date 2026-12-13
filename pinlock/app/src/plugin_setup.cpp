#include "plugin_setup.h"

#include "../../../ps4kit/src/pk.h"
#include "../../../ps4kit/src/system.h"

#include <cctype>
#include <sstream>
#include <vector>

namespace {

const char *GOLDHEN = "/data/GoldHEN";
const char *PRX_DEST = "/data/GoldHEN/plugins/pinlock.prx";
const char *INI = "/data/GoldHEN/plugins.ini";
const char *ENTRY = "/data/GoldHEN/plugins/pinlock.prx";

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::vector<std::string> split_lines(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            out.push_back(cur);
            cur.clear();
        } else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string join(const std::vector<std::string> &lines) {
    std::string o;
    for (auto &l : lines) o += l + "\n";
    return o;
}

}  // namespace

bool ini_has_entry(const std::string &ini, const std::string &line) {
    bool in_default = false;
    for (auto &raw : split_lines(ini)) {
        std::string l = trim(raw);
        if (!l.empty() && l[0] == '[') in_default = l == "[default]";
        else if (in_default && l == line) return true;
    }
    return false;
}

std::string ini_with_entry(const std::string &ini, const std::string &line) {
    if (ini_has_entry(ini, line)) return ini;
    auto lines = split_lines(ini);
    for (size_t i = 0; i < lines.size(); i++) {
        if (trim(lines[i]) == "[default]") {
            lines.insert(lines.begin() + i + 1, line);
            return join(lines);
        }
    }
    // Kein [default]-Abschnitt: vorne anlegen, damit er vor Titel-Abschnitten steht
    std::vector<std::string> out{"[default]", line, ""};
    out.insert(out.end(), lines.begin(), lines.end());
    return join(out);
}

std::string ini_without_entry(const std::string &ini, const std::string &line) {
    auto lines = split_lines(ini);
    std::vector<std::string> out;
    bool in_default = false;
    for (auto &raw : lines) {
        std::string l = trim(raw);
        if (!l.empty() && l[0] == '[') in_default = l == "[default]";
        if (in_default && l == line) continue;
        out.push_back(raw);
    }
    return join(out);
}

PluginStatus plugin_status() {
    PluginStatus s;
    s.goldhen_dir = pk::file_exists(pk::sys_path(GOLDHEN));
    std::string have, bundled, ini;
    s.prx_present = pk::read_file(pk::sys_path(PRX_DEST), have) && !have.empty();
    if (s.prx_present && pk::read_file(pk::asset_path("pinlock.prx"), bundled)) s.prx_current = have == bundled;
    if (pk::read_file(pk::sys_path(INI), ini)) s.ini_entry = ini_has_entry(ini, ENTRY);
    return s;
}

std::string plugin_install() {
    if (!pk::file_exists(pk::sys_path(GOLDHEN))) return "GoldHEN-Ordner /data/GoldHEN nicht gefunden.";
    std::string prx;
    if (!pk::read_file(pk::asset_path("pinlock.prx"), prx) || prx.empty()) return "pinlock.prx fehlt im Paket.";
    pk::make_dirs(pk::sys_path("/data/GoldHEN/plugins"));
    if (!pk::write_file(pk::sys_path(PRX_DEST), prx)) return "Plugin konnte nicht kopiert werden.";
    std::string ini;
    pk::read_file(pk::sys_path(INI), ini);  // fehlt die Datei, legen wir sie an
    std::string updated = ini_with_entry(ini, ENTRY);
    if (updated != ini && !pk::write_file(pk::sys_path(INI), updated)) return "plugins.ini konnte nicht geschrieben werden.";
    pk::log("Plugin eingerichtet");
    return "";
}

std::string plugin_remove() {
    std::string ini;
    if (pk::read_file(pk::sys_path(INI), ini)) {
        std::string updated = ini_without_entry(ini, ENTRY);
        if (updated != ini && !pk::write_file(pk::sys_path(INI), updated))
            return "plugins.ini konnte nicht geschrieben werden.";
    }
    remove(pk::sys_path(PRX_DEST).c_str());
    return "";
}
