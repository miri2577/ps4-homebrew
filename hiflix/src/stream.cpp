#include "stream.h"

#include "net.h"

#include "pk.h"

#include <algorithm>
#include <cstring>
#include <unistd.h>

HttpStream::HttpStream(const std::string &url, const std::vector<std::string> &headers)
    : url_(url), headers_(headers) {}

HttpStream::~HttpStream() {
    abort();
    // auf den Vorlade-Thread warten (er hält this)
    while (threads_.load() > 0) usleep(5000);
}

void HttpStream::abort() {
    abort_ = true;
    jobs::Lock l(m_);
    c_.broadcast();
}

bool HttpStream::fetch(int64_t index, std::string &out, std::string &err) {
    const int64_t off = index * BLOCK;
    int64_t len = BLOCK;
    if (size_ > 0) len = std::min<int64_t>(BLOCK, size_ - off);
    if (len <= 0) {
        out.clear();
        return true;
    }
    for (int attempt = 0; attempt < 4 && !abort_; attempt++) {
        uint64_t total = 0;
        if (net::client().get_range(url_, headers_, (uint64_t)off, (uint64_t)len, out, &total, err)) {
            if (size_ < 0 && total > 0) size_ = (int64_t)total;
            return true;
        }
        pk::log("stream: Block %lld Versuch %d: %s", (long long)index, attempt + 1, err.c_str());
        usleep(300000 * (attempt + 1));
    }
    return false;
}

bool HttpStream::open(std::string &err) {
    std::string b0;
    if (!fetch(0, b0, err)) return false;
    if (size_ < 0) size_ = (int64_t)b0.size();  // Server ohne Content-Range
    {
        jobs::Lock l(m_);
        blocks_[0] = std::make_shared<std::string>(std::move(b0));
    }
    threads_++;
    if (!jobs::spawn(prefetch_entry, this, 1024 * 1024)) threads_--;
    return true;
}

void *HttpStream::prefetch_entry(void *self) {
    HttpStream *s = (HttpStream *)self;
    s->prefetch_loop();
    s->threads_--;
    return nullptr;
}

void HttpStream::prefetch_loop() {
    const int64_t last = size_ > 0 ? (size_ - 1) / BLOCK : 0;
    while (!abort_) {
        int64_t want = -1;
        {
            jobs::Lock l(m_);
            int64_t cur = pos_ / BLOCK;
            // Alte Blöcke weit hinter / vor der Position verwerfen
            for (auto it = blocks_.begin(); it != blocks_.end();) {
                if (it->first < cur - 2 || it->first > cur + AHEAD * 2) it = blocks_.erase(it);
                else ++it;
            }
            for (int64_t i = cur; i <= std::min(last, cur + AHEAD); i++) {
                if (!blocks_.count(i) && !inflight_.count(i)) {
                    want = i;
                    break;
                }
            }
            if (want >= 0) inflight_.insert(want);
        }
        if (want < 0) {  // Puffer voll: kurz warten, die Leseposition wandert weiter
            usleep(20000);
            continue;
        }
        std::string data, err;
        bool ok = fetch(want, data, err);
        {
            jobs::Lock l(m_);
            inflight_.erase(want);
            if (ok) blocks_[want] = std::make_shared<std::string>(std::move(data));
            c_.broadcast();
        }
        if (!ok) usleep(500000);  // Netz weg: nicht im Kreis hämmern
    }
}

std::shared_ptr<std::string> HttpStream::block(int64_t index, std::string &err) {
    jobs::Lock l(m_);
    double since = pk::now();
    for (;;) {
        if (abort_) {
            err = "abgebrochen";
            return nullptr;
        }
        auto it = blocks_.find(index);
        if (it != blocks_.end()) {
            waiting_ = false;
            return it->second;
        }
        waiting_ = true;
        if (!inflight_.count(index)) {
            // selbst laden (Sprung beim Spulen)
            inflight_.insert(index);
            m_.unlock();
            std::string data;
            bool ok = fetch(index, data, err);
            m_.lock();
            inflight_.erase(index);
            if (!ok) {
                waiting_ = false;
                c_.broadcast();
                return nullptr;
            }
            auto p = std::make_shared<std::string>(std::move(data));
            blocks_[index] = p;
            c_.broadcast();
            waiting_ = false;
            return p;
        }
        c_.wait(m_);
        if (pk::now() - since > 90) {
            err = "Zeitüberschreitung";
            waiting_ = false;
            return nullptr;
        }
    }
}

int HttpStream::read(uint8_t *buf, int n) {
    int done = 0;
    while (done < n) {
        int64_t p = pos_;
        if (size_ >= 0 && p >= size_) break;
        int64_t idx = p / BLOCK, off = p % BLOCK;
        std::string err;
        auto b = block(idx, err);
        if (!b) {
            if (done > 0) break;
            pk::log("stream: Lesefehler bei %lld: %s", (long long)p, err.c_str());
            return -1;
        }
        if (off >= (int64_t)b->size()) break;
        int take = (int)std::min<int64_t>(n - done, (int64_t)b->size() - off);
        memcpy(buf + done, b->data() + off, (size_t)take);
        done += take;
        pos_ += take;
    }
    return done;
}

int64_t HttpStream::seek(int64_t offset, int whence) {
    if (whence == 0x10000) return size_;  // AVSEEK_SIZE
    int64_t np = pos_;
    switch (whence & 3) {
    case 0: np = offset; break;
    case 1: np += offset; break;
    case 2: np = size_ + offset; break;
    }
    if (np < 0) return -1;
    pos_ = np;
    return np;
}

double HttpStream::buffered_ahead() const {
    jobs::Lock l(m_);
    int64_t cur = pos_ / BLOCK, n = 0;
    while (blocks_.count(cur + n)) n++;
    return n * (BLOCK / 1048576.0);
}
