// Video über HTTP-Range lesen: Blöcke zu 2 MB, ein Hintergrund-Thread lädt
// vor der Leseposition voraus. Für FFmpeg als AVIOContext nutzbar.
#pragma once

#include "jobs.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class HttpStream {
public:
    static constexpr int64_t BLOCK = 2 * 1024 * 1024;
    static constexpr int AHEAD = 12;  // Blöcke voraus (24 MB)

    HttpStream(const std::string &url, const std::vector<std::string> &headers);
    ~HttpStream();

    bool open(std::string &err);  // lädt Block 0, ermittelt die Größe
    int read(uint8_t *buf, int n);  // < 0 = Fehler, 0 = Ende
    int64_t seek(int64_t offset, int whence);  // whence wie lseek, 0x10000 = Größe
    int64_t size() const { return size_; }
    int64_t pos() const { return pos_; }
    void abort();
    bool waiting() const { return waiting_; }  // gerade auf Netz am Warten
    double buffered_ahead() const;  // vorgeladene Bytes ab Leseposition (MB)

private:
    static void *prefetch_entry(void *self);
    void prefetch_loop();
    bool fetch(int64_t index, std::string &out, std::string &err);
    std::shared_ptr<std::string> block(int64_t index, std::string &err);

    std::string url_;
    std::vector<std::string> headers_;
    int64_t size_ = -1;
    std::atomic<int64_t> pos_{0};
    std::atomic<bool> abort_{false};
    std::atomic<bool> waiting_{false};
    std::atomic<int> threads_{0};

    mutable jobs::Mutex m_;
    jobs::Cond c_;
    std::map<int64_t, std::shared_ptr<std::string>> blocks_;
    std::set<int64_t> inflight_;
};
