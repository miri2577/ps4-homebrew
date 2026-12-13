// Installierte Spiele und Bibliotheksordner der PS4 lesen.
#pragma once

#include <string>
#include <vector>

struct Game {
    std::string id;    // CUSA12345
    std::string name;  // Anzeigename
    std::string icon;  // Pfad zu icon0.png
};

struct Folder {
    std::string id;
    std::string name;
    std::vector<std::string> members;  // Title-IDs
};

struct Library {
    std::vector<Game> games;
    std::vector<Folder> folders;
    std::string source;  // "app.db" oder "appmeta" (für die Diagnose)
    std::string note;    // Hinweis, wenn etwas fehlt
};

// Liest app.db (Kopie in tmp_dir) und /user/appmeta. Braucht Jailbreak.
Library load_library(const std::string &tmp_dir);
