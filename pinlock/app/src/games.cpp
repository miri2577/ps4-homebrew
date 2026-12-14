#include "games.h"

#include "../../../ps4kit/src/pk.h"
#include "../../../ps4kit/src/system.h"
#include "../../../ps4kit/third_party/sqlite3.h"

#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <map>
#include <set>

namespace {

const char *APP_DB = "/system_data/priv/mms/app.db";
const char *APPMETA = "/user/appmeta";

bool is_system_title(const std::string &id) {
    return id.size() < 9 || id.rfind("NPXS", 0) == 0;
}

// Titel aus param.sfo (Fallback, wenn app.db nicht lesbar ist).
std::string sfo_title(const std::string &path) {
    std::string d;
    if (!pk::read_file(path, d) || d.size() < 20 || memcmp(d.data(), "\0PSF", 4) != 0) return "";
    auto u32 = [&](size_t o) -> uint32_t {
        return o + 4 <= d.size() ? (uint8_t)d[o] | (uint8_t)d[o + 1] << 8 | (uint8_t)d[o + 2] << 16 |
                                       (uint32_t)(uint8_t)d[o + 3] << 24
                                 : 0;
    };
    uint32_t keys = u32(8), data = u32(12), count = u32(16);
    for (uint32_t i = 0; i < count && i < 512; i++) {
        size_t e = 20 + i * 16;
        if (e + 16 > d.size()) break;
        uint16_t key_off = (uint8_t)d[e] | (uint8_t)d[e + 1] << 8;
        uint32_t len = u32(e + 4), off = u32(e + 12);
        size_t kp = keys + key_off;
        if (kp >= d.size()) continue;
        if (strcmp(d.c_str() + kp, "TITLE") == 0 && data + off + len <= d.size()) {
            std::string v = d.substr(data + off, len);
            while (!v.empty() && v.back() == '\0') v.pop_back();
            return v;
        }
    }
    return "";
}

bool copy_file(const std::string &from, const std::string &to) {
    std::string d;
    return pk::read_file(from, d) && !d.empty() && pk::write_file(to, d);
}

std::vector<std::string> columns(sqlite3 *db, const std::string &table) {
    std::vector<std::string> out;
    sqlite3_stmt *st;
    std::string q = "PRAGMA table_info(\"" + table + "\")";
    if (sqlite3_prepare_v2(db, q.c_str(), -1, &st, nullptr) != SQLITE_OK) return out;
    while (sqlite3_step(st) == SQLITE_ROW) out.push_back((const char *)sqlite3_column_text(st, 1));
    sqlite3_finalize(st);
    return out;
}

std::string text(sqlite3_stmt *st, int col) {
    const unsigned char *t = sqlite3_column_text(st, col);
    return t ? (const char *)t : "";
}

// Liest alle tbl_appbrowse_*-Tabellen (eine je Benutzer).
void read_appdb(sqlite3 *db, std::map<std::string, Game> &games, std::map<std::string, Folder> &folders,
                std::string &note) {
    std::vector<std::string> tables;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'tbl_appbrowse_%'",
                           -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) tables.push_back(text(st, 0));
        sqlite3_finalize(st);
    }
    pk::log("app.db: %zu Benutzertabellen", tables.size());
    for (const std::string &t : tables) {
        auto cols = columns(db, t);
        auto has = [&](const char *c) { return std::find(cols.begin(), cols.end(), c) != cols.end(); };
        if (!has("titleId") || !has("titleName")) continue;
        bool folders_ok = has("folderType") && has("parentFolderId");
        if (!folders_ok) note = "Ordner werden von dieser Firmware nicht in app.db geführt.";
        std::string q = std::string("SELECT titleId, titleName, ") + (folders_ok ? "folderType, parentFolderId" : "0, ''") +
                        " FROM \"" + t + "\"";
        if (sqlite3_prepare_v2(db, q.c_str(), -1, &st, nullptr) != SQLITE_OK) {
            pk::log("app.db: %s nicht lesbar: %s", t.c_str(), sqlite3_errmsg(db));
            continue;
        }
        std::vector<std::pair<std::string, std::string>> membership;  // titleId -> folderId
        while (sqlite3_step(st) == SQLITE_ROW) {
            std::string id = text(st, 0), name = text(st, 1);
            int ftype = sqlite3_column_int(st, 2);
            std::string parent = text(st, 3);
            if (id.empty()) continue;
            if (ftype != 0) {  // Ordner-Eintrag
                Folder &f = folders[id];
                f.id = id;
                if (!name.empty()) f.name = name;
                continue;
            }
            if (is_system_title(id)) continue;
            Game &g = games[id];
            g.id = id;
            if (!name.empty()) g.name = name;
            if (!parent.empty() && parent != "0") membership.emplace_back(id, parent);
        }
        sqlite3_finalize(st);
        for (auto &m : membership) {
            auto it = folders.find(m.second);
            if (it == folders.end()) continue;
            if (std::find(it->second.members.begin(), it->second.members.end(), m.first) == it->second.members.end())
                it->second.members.push_back(m.first);
        }
    }
}

}  // namespace

Library load_library(const std::string &tmp_dir) {
    Library lib;
    std::map<std::string, Game> games;
    std::map<std::string, Folder> folders;

    std::string copy = tmp_dir + "app.db.copy";
    if (copy_file(pk::sys_path(APP_DB), copy)) {
        // Auf der PS4 scheitert das normale Öffnen (Sperren/Dateisystem der
        // Sandbox). Deshalb nacheinander: unveränderlich, ohne Sperren, normal.
        struct Try { std::string name; int flags; const char *vfs; };
        const Try tries[] = {
            {"file:" + copy + "?immutable=1", SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr},
            {copy, SQLITE_OPEN_READONLY, "unix-none"},
            {copy, SQLITE_OPEN_READONLY, nullptr},
        };
        sqlite3 *db = nullptr;
        bool opened = false;
        for (const Try &t : tries) {
            int rc = sqlite3_open_v2(t.name.c_str(), &db, t.flags, t.vfs);
            if (rc == SQLITE_OK) rc = sqlite3_exec(db, "SELECT count(*) FROM sqlite_master", nullptr, nullptr, nullptr);
            if (rc == SQLITE_OK) {
                opened = true;
                pk::log("app.db geöffnet (%s%s)", t.vfs ? t.vfs : "Standard", t.flags & SQLITE_OPEN_URI ? ", immutable" : "");
                break;
            }
            pk::log("app.db: öffnen fehlgeschlagen (%s): %d %s", t.vfs ? t.vfs : "Standard", rc,
                    db ? sqlite3_errmsg(db) : "-");
            sqlite3_close(db);
            db = nullptr;
        }
        if (opened) {
            read_appdb(db, games, folders, lib.note);
            lib.source = "app.db";
        }
        sqlite3_close(db);
        remove(copy.c_str());
    } else {
        pk::log("app.db nicht lesbar (%s)", pk::sys_path(APP_DB).c_str());
        lib.note = "Spieldatenbank nicht lesbar - Ordner sind nicht verfügbar.";
    }

    // Symbole und fehlende Spiele aus /user/appmeta
    std::string meta = pk::sys_path(APPMETA);
    if (DIR *d = opendir(meta.c_str())) {
        while (dirent *e = readdir(d)) {
            std::string id = e->d_name;
            if (id == "." || id == ".." || is_system_title(id)) continue;
            std::string dir = meta + "/" + id;
            std::string icon = dir + "/icon0.png";
            if (!pk::file_exists(icon)) continue;
            Game &g = games[id];
            g.id = id;
            g.icon = icon;
            if (g.name.empty()) g.name = sfo_title(dir + "/param.sfo");
            if (lib.source.empty()) lib.source = "appmeta";
        }
        closedir(d);
    }

    for (auto &kv : games) {
        if (kv.second.name.empty()) kv.second.name = kv.first;
        lib.games.push_back(kv.second);
    }
    std::sort(lib.games.begin(), lib.games.end(), [](const Game &a, const Game &b) {
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    for (auto &kv : folders) {
        if (kv.second.name.empty()) kv.second.name = kv.first;
        // Nur Mitglieder behalten, die wirklich installiert sind
        std::vector<std::string> keep;
        for (auto &m : kv.second.members)
            if (games.count(m)) keep.push_back(m);
        kv.second.members = keep;
        lib.folders.push_back(kv.second);
    }
    std::sort(lib.folders.begin(), lib.folders.end(), [](const Folder &a, const Folder &b) {
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    pk::log("Bibliothek: %zu Spiele, %zu Ordner (Quelle %s)", lib.games.size(), lib.folders.size(),
            lib.source.c_str());
    return lib;
}
