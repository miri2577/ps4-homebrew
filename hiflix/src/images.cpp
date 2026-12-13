#include "images.h"

#include "net.h"

#include "image.h"
#include "jobs.h"
#include "pk.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>

namespace images {

namespace {

struct Entry {
    Image img;
    bool loading = false;
    bool failed = false;
    double failed_at = 0;
    uint64_t last_used = 0;
    size_t bytes = 0;
};

std::map<std::string, Entry> g_cache;
uint64_t g_frame = 0;
double g_now = 0;
size_t g_budget = 140u * 1024 * 1024;
size_t g_used = 0;
bool g_dir_ready = false;

uint64_t fnv(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

std::string disk_path(const std::string &url) {
    char buf[32];
    snprintf(buf, sizeof buf, "%016llx.img", (unsigned long long)fnv(url));
    return pk::data_path("cache/") + buf;
}

void evict() {
    while (g_used > g_budget) {
        auto victim = g_cache.end();
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
            if (!it->second.img.tex.valid() || it->second.last_used + 2 >= g_frame) continue;
            if (victim == g_cache.end() || it->second.last_used < victim->second.last_used) victim = it;
        }
        if (victim == g_cache.end()) return;
        g_used -= victim->second.bytes;
        gfx::texture_free(victim->second.img.tex);
        g_cache.erase(victim);
    }
}

}  // namespace

std::string tmdb(const std::string &path, const char *size) {
    if (path.empty()) return "";
    std::string base = "https://image.tmdb.org/t/p/";
#ifndef PK_PS4
    if (const char *b = getenv("HIFLIX_IMG_BASE")) base = b;  // Test-Attrappe
#endif
    return base + size + path;
}

const Image *get(const std::string &url, int max_w, bool urgent) {
    if (url.empty()) return nullptr;
    std::string key = url + "#" + std::to_string(max_w);
    Entry &e = g_cache[key];
    e.last_used = g_frame;
    if (e.img.tex.valid()) return &e.img;
    if (e.loading) return nullptr;
    if (e.failed && g_now - e.failed_at < 30) return nullptr;
    if (!g_dir_ready) {
        pk::make_dirs(pk::data_path("cache"));
        g_dir_ready = true;
    }
    e.loading = true;
    e.failed = false;
    net::images().post(
        [url, key, max_w]() {
            std::string path = disk_path(url), bytes;
            bool from_disk = pk::read_file(path, bytes) && !bytes.empty();
            if (!from_disk) {
                http::Request req;
                req.url = url;
                req.timeout_s = 20;
                req.max_body = 8u * 1024 * 1024;
                http::Response res;
                if (net::client().send(req, res) && res.status == 200) {
                    bytes.swap(res.body);
                    pk::write_file(path, bytes);
                }
            }
            auto px = std::make_shared<image::Pixels>(bytes.empty() ? image::Pixels{} : image::decode(bytes, max_w));
            jobs::post_main([key, px]() {
                auto it = g_cache.find(key);
                if (it == g_cache.end()) return;
                Entry &e = it->second;
                e.loading = false;
                if (!px->ok()) {
                    e.failed = true;
                    e.failed_at = g_now;
                    return;
                }
                e.img.tex = gfx::texture_create(px->w, px->h, px->rgba.data());
                e.img.loaded_at = g_now;
                e.bytes = px->rgba.size();
                g_used += e.bytes;
            });
        },
        urgent);
    return nullptr;
}

void frame(double now) {
    g_now = now;
    g_frame++;
    evict();
}

void set_budget_mb(int mb) { g_budget = (size_t)mb * 1024 * 1024; }

}  // namespace images
