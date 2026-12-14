// Videoplayer auf FFmpeg: liest über HttpStream (oder eine lokale Datei),
// dekodiert Bild und Ton in eigenen Threads, der Ton ist die Uhr.
//
// Hauptthread: update() jeden Frame aufrufen, dann texture() zeichnen.
#pragma once

#include "gfx.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

class Player {
public:
    enum State { IDLE, OPENING, PLAYING, ENDED, FAILED };

    struct Track {
        int stream = -1;  // FFmpeg-Streamnummer
        std::string label;
    };

    Player();
    ~Player();

    // url: http(s)://... oder Dateipfad. start: Startposition in Sekunden.
    void open(const std::string &url, const std::vector<std::string> &headers, double start);
    void close();

    void update();  // Hauptthread: nächstes Bild hochladen
    const gfx::Texture &texture() const { return tex_[cur_]; }
    float texture_u1() const { return u1_; }  // genutzter Anteil der (aufgefüllten) Texturbreite
    float aspect() const;  // Anzeige-Seitenverhältnis

    State state() const;
    std::string error() const;
    bool buffering() const;
    double position() const;
    double duration() const;
    bool paused() const { return paused_; }
    void set_paused(bool p);
    void seek(double seconds);  // absolut

    std::vector<Track> audio_tracks() const;
    std::vector<Track> subtitle_tracks() const;
    int audio_track() const;     // Streamnummer
    int subtitle_track() const;  // -1 = aus
    void select_audio(int stream);
    void select_subtitle(int stream);
    // Aktueller Untertiteltext ("" = keiner)
    std::string subtitle_text() const;
    // Externe SRT-Datei (Inhalt) als Untertitel einsetzen.
    void set_external_subtitles(const std::string &srt);

    // Diagnose (Dreieck im Player)
    std::string stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    gfx::Texture tex_[2];  // abwechselnd beschreiben, wenn das schneller ist
    int cur_ = 0;
    float u1_ = 1.0f;
    double smooth_clock_ = 0, smooth_wall_ = 0, clock_jitter_ = 0;
    std::atomic<bool> paused_{false};
};
