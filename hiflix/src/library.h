// HiDrive-Bibliothek: Filme und Serien aus /Pigflix/Filme und /Pigflix/Serien
// (wie PigFlix), Metadaten von TMDB, Cache als JSON in /data/hiflix.
//
// Alle Daten gehören dem Hauptthread. Netzwerkarbeit läuft im Hintergrund und
// schickt Ergebnisse per jobs::post_main zurück.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct Config {
    std::string user, pass;
    std::string tmdb_key;
    std::string lang = "de-DE";
    std::string webdav = "https://webdav.hidrive.strato.com/users";
    bool coverflow = false;  // zuletzt gewählte Ansicht
    bool configured() const { return !user.empty() && !pass.empty(); }
};

struct Item {
    std::string path;  // HiDrive-Pfad, z. B. /Pigflix/Filme/Heat (1995)
    std::string name;  // Ordner- bzw. Dateiname
    bool series = false;
    int64_t modified = 0;
    std::string poster, backdrop, overview, year, genres;
    double rating = 0;
    int runtime = 0;  // Minuten (Film) bzw. Folgenlänge
    int tmdb_id = 0;
    std::string video;  // Film: Hauptdatei
    int64_t video_size = 0;
    bool meta = false;
    int64_t tried = 0;

    std::string title() const;  // bereinigter Titel
};

struct Episode {
    std::string name, path;
    int64_t size = 0;
    int number = -1;
    std::string title, overview, still;  // aus TMDB, falls vorhanden
};

struct Season {
    std::string name, path;
    int number = 0;
    std::vector<Episode> episodes;
};

struct Progress {
    double pos = 0, dur = 0;
    int64_t at = 0;
    bool watched() const { return dur > 0 && pos / dur > 0.92; }
    float fraction() const { return dur > 0 ? (float)(pos / dur) : 0.0f; }
};

class Library {
public:
    Config cfg;
    std::vector<Item> movies, series;
    std::map<std::string, Progress> progress;  // Videopfad -> Stand

    bool scanning = false;
    std::string status;  // Fehlertext oder ""
    int64_t cached_at = 0;

    void load();  // Konfiguration, Cache, Fortschritt
    void save_config();
    void save_cache();
    void save_progress();

    // Neu einlesen (im Hintergrund). done() kommt im Hauptthread.
    void refresh(std::function<void()> done = nullptr);
    // Staffeln einer Serie laden (Hintergrund).
    void seasons(const Item &series, std::function<void(std::vector<Season>, std::string err)> done);

    std::string url(const std::string &path) const;  // WebDAV-URL
    std::vector<std::string> auth_headers() const;
    void set_progress(const std::string &video, double pos, double dur);
    const Progress *progress_for(const std::string &video) const;

    // Zuletzt angesehen (neueste zuerst), Videopfad + zugehöriger Eintrag
    std::vector<std::pair<std::string, const Item *>> continue_watching(size_t max) const;

private:
    void fill_meta();
};

// Zugangsdaten prüfen (Hintergrund): "" = ok, sonst Fehlermeldung.
void check_login(const Config &cfg, std::function<void(std::string)> done);
