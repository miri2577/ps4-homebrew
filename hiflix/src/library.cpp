#include "library.h"

#include "net.h"
#include "titles.h"

#include "http.h"
#include "jobs.h"
#include "json.h"
#include "pk.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstring>
#include <memory>

// Standard-Schlüssel wie in PigFlix (AppConstants.defaultTmdbApiKey);
// in den Einstellungen überschreibbar.
#ifndef HIFLIX_TMDB_KEY
#define HIFLIX_TMDB_KEY ""
#endif

namespace {

// --- WebDAV -----------------------------------------------------------------------

struct Entry {
    std::string name, path;
    bool dir = false;
    int64_t size = 0;
    int64_t modified = 0;
};

// Inhalt des ersten Elements <prefix:name>...</prefix:name> in s[from, to).
bool tag(const std::string &s, size_t from, size_t to, const char *name, std::string &out, bool *empty_tag = nullptr) {
    const size_t n = strlen(name);
    size_t p = from;
    while (true) {
        p = s.find(name, p);
        if (p == std::string::npos || p >= to) return false;
        // davor muss "<" oder "<prefix:" stehen
        size_t lt = s.rfind('<', p);
        bool ok = lt != std::string::npos && lt >= from && s[lt + 1] != '/';
        if (ok) {
            for (size_t i = lt + 1; i < p; i++)
                if (!(isalnum((unsigned char)s[i]) || s[i] == ':' || s[i] == '_' || s[i] == '-')) ok = false;
            if (p > lt + 1 && s[p - 1] != ':') ok = false;
        }
        char after = p + n < s.size() ? s[p + n] : 0;
        if (ok && (after == '>' || after == ' ' || after == '/' || after == '\t' || after == '\r' || after == '\n')) {
            size_t gt = s.find('>', p);
            if (gt == std::string::npos || gt >= to) return false;
            if (s[gt - 1] == '/') {  // <x:collection/>
                if (empty_tag) *empty_tag = true;
                out.clear();
                return true;
            }
            size_t close = s.find("</", gt);
            while (close != std::string::npos && close < to) {
                size_t e = s.find('>', close);
                std::string inner = s.substr(close + 2, e - close - 2);
                size_t colon = inner.find(':');
                if ((colon == std::string::npos ? inner : inner.substr(colon + 1)) == name) {
                    out = s.substr(gt + 1, close - gt - 1);
                    if (empty_tag) *empty_tag = false;
                    return true;
                }
                close = s.find("</", close + 2);
            }
            return false;
        }
        p += n;
    }
}

std::string xml_unescape(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '&') {
            if (!s.compare(i, 5, "&amp;")) { o += '&'; i += 4; continue; }
            if (!s.compare(i, 4, "&lt;")) { o += '<'; i += 3; continue; }
            if (!s.compare(i, 4, "&gt;")) { o += '>'; i += 3; continue; }
            if (!s.compare(i, 6, "&quot;")) { o += '"'; i += 5; continue; }
            if (!s.compare(i, 6, "&apos;")) { o += '\''; i += 5; continue; }
        }
        o += s[i];
    }
    return o;
}

// "Sat, 13 Dec 2026 10:00:00 GMT" -> Unix-Zeit
int64_t http_date(const std::string &s) {
    static const char *mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int d, y, h, mi, se;
    char m[4] = {0};
    size_t comma = s.find(',');
    const char *p = s.c_str() + (comma == std::string::npos ? 0 : comma + 1);
    if (sscanf(p, " %d %3s %d %d:%d:%d", &d, m, &y, &h, &mi, &se) != 6) return 0;
    int mo = 0;
    for (int i = 0; i < 12; i++)
        if (!strcmp(m, mon[i])) mo = i + 1;
    if (!mo) return 0;
    // Tage seit 1970 (Howard Hinnant, days_from_civil)
    y -= mo <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    return days * 86400 + h * 3600 + mi * 60 + se;
}

std::string encode_path(const std::string &path) {
    std::string o;
    size_t i = 0;
    while (i < path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j > i) o += http::url_encode(path.substr(i, j - i));
        if (j < path.size()) o += '/';
        i = j + 1;
    }
    return o;
}

bool list_dir(const Config &cfg, const std::string &path, std::vector<Entry> &out, std::string &err) {
    http::Request req;
    req.method = "PROPFIND";
    req.url = cfg.webdav + "/" + http::url_encode(cfg.user) + encode_path(path.empty() ? "/" : path);
    req.headers = {http::basic_auth(cfg.user, cfg.pass), "Depth: 1", "Content-Type: application/xml; charset=utf-8"};
    req.body =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop>"
        "<d:resourcetype/><d:getcontentlength/><d:getlastmodified/></d:prop></d:propfind>";
    req.timeout_s = 25;
    http::Response res;
    if (!net::client().send(req, res)) {
        err = "Verbindungsfehler: " + res.error;
        return false;
    }
    if (res.status == 401) {
        err = "HiDrive-Anmeldung ungültig";
        return false;
    }
    if (res.status != 207) {
        err = "HiDrive antwortet mit HTTP " + std::to_string(res.status);
        return false;
    }
    const std::string base = "/users/" + cfg.user;
    const std::string &s = res.body;
    // Blöcke <x:response> ... </x:response>
    std::vector<std::pair<size_t, size_t>> blocks;
    size_t p = 0;
    while (true) {
        std::string inner;
        size_t start = s.find("response", p);
        if (start == std::string::npos) break;
        size_t lt = s.rfind('<', start);
        if (lt == std::string::npos || s[lt + 1] == '/' || s.compare(start, 9, "responses") == 0 ||
            (s[start + 8] != '>' && s[start + 8] != ' ')) {
            p = start + 8;
            continue;
        }
        // nächstes schließendes Tag "</...response>"
        size_t close = start + 8;
        while (true) {
            close = s.find("response>", close);
            if (close == std::string::npos) break;
            size_t clt = s.rfind('<', close);
            if (clt != std::string::npos && s[clt + 1] == '/') break;
            close += 9;
        }
        if (close == std::string::npos) break;
        blocks.emplace_back(lt, close);
        p = close + 9;
    }
    bool first = true;
    for (auto &b : blocks) {
        std::string href;
        if (!tag(s, b.first, b.second, "href", href)) continue;
        std::string h = http::url_decode(xml_unescape(href));
        while (h.size() > 1 && h.back() == '/') h.pop_back();
        // Absolute URL? Nur den Pfad behalten
        size_t scheme = h.find("://");
        if (scheme != std::string::npos) {
            size_t slash = h.find('/', scheme + 3);
            h = slash == std::string::npos ? "/" : h.substr(slash);
        }
        std::string name = h.substr(h.rfind('/') + 1);
        std::string item_path = h.rfind(base, 0) == 0 ? h.substr(base.size()) : (path == "/" ? "/" + name : path + "/" + name);
        if (item_path.empty()) item_path = "/";
        // Der erste Block ist der Ordner selbst
        std::string norm = path;
        while (norm.size() > 1 && norm.back() == '/') norm.pop_back();
        if (item_path == norm || (first && name.empty())) {
            first = false;
            continue;
        }
        first = false;
        if (name.empty()) continue;
        Entry e;
        e.name = name;
        e.path = item_path;
        std::string tmp;
        bool empty = false;
        e.dir = tag(s, b.first, b.second, "collection", tmp, &empty);
        if (tag(s, b.first, b.second, "getcontentlength", tmp)) e.size = atoll(tmp.c_str());
        if (tag(s, b.first, b.second, "getlastmodified", tmp)) e.modified = http_date(tmp);
        out.push_back(e);
    }
    return true;
}

// --- TMDB ---------------------------------------------------------------------------

const char *genre_name(int id) {
    switch (id) {
    case 28: return "Action";
    case 12: return "Abenteuer";
    case 16: return "Animation";
    case 35: return "Komödie";
    case 80: return "Krimi";
    case 99: return "Dokumentarfilm";
    case 18: return "Drama";
    case 10751: return "Familie";
    case 14: return "Fantasy";
    case 36: return "Historie";
    case 27: return "Horror";
    case 10402: return "Musik";
    case 9648: return "Mystery";
    case 10749: return "Liebesfilm";
    case 878: return "Science Fiction";
    case 10770: return "TV-Film";
    case 53: return "Thriller";
    case 10752: return "Kriegsfilm";
    case 37: return "Western";
    case 10759: return "Action & Adventure";
    case 10762: return "Kids";
    case 10763: return "News";
    case 10764: return "Reality";
    case 10765: return "Sci-Fi & Fantasy";
    case 10766: return "Soap";
    case 10767: return "Talk";
    case 10768: return "War & Politics";
    default: return nullptr;
    }
}

std::string tmdb_base() {
#ifndef PK_PS4
    if (const char *b = getenv("HIFLIX_TMDB_BASE")) return b;  // Test-Attrappe
#endif
    return "https://api.themoviedb.org/3";
}

bool tmdb_get(const std::string &key, const std::string &path, const std::string &query, json::Value &out) {
    http::Request req;
    req.url = tmdb_base() + path + "?api_key=" + key + query;
    req.timeout_s = 15;
    http::Response res;
    if (!net::client().send(req, res) || res.status != 200) return false;
    return json::parse(res.body, out);
}

std::vector<const json::Value *> tmdb_search(const Config &cfg, const json::Value &store, const char *kind) {
    std::vector<const json::Value *> out;
    for (auto &m : store["results"].arr)
        if (!m["poster_path"].is_null() || !m["backdrop_path"].is_null()) out.push_back(&m);
    (void)cfg;
    (void)kind;
    return out;
}

// Treffer (Suche oder Abruf per ID) in den Eintrag übernehmen.
void apply_meta(Item &item, const json::Value &m, const std::string &fyear) {
    item.tmdb_id = (int)m["id"].integer();
    item.poster = m["poster_path"].str();
    item.backdrop = m["backdrop_path"].str();
    item.overview = m["overview"].str();
    std::string date = m["release_date"].str(m["first_air_date"].str());
    item.year = date.size() >= 4 ? date.substr(0, 4) : fyear;
    item.rating = m["vote_average"].num();
    std::string g;
    for (auto &id : m["genre_ids"].arr)
        if (const char *n = genre_name((int)id.integer())) g += (g.empty() ? "" : ", ") + std::string(n);
    for (auto &gv : m["genres"].arr) {  // Abruf per ID liefert Namen
        std::string n = gv["name"].str();
        if (!n.empty()) g += (g.empty() ? "" : ", ") + n;
    }
    item.genres = g;
    if (m["runtime"].integer() > 0) item.runtime = (int)m["runtime"].integer();
}

// Sucht und füllt die Metadaten eines Eintrags. Liefert false bei Netzfehler.
// forced > 0: von Hand gewählte TMDB-ID, keine Suche.
bool lookup(const Config &cfg, Item &item, int forced = 0) {
    const std::string kind = item.series ? "tv" : "movie";
    const std::string title = item.title();
    const std::string fyear = titles::year(item.name);
    if (forced > 0) {
        json::Value m;
        if (!tmdb_get(cfg.tmdb_key, "/" + kind + "/" + std::to_string(forced), "&language=" + cfg.lang, m)) return false;
        apply_meta(item, m, fyear);
        item.manual = true;
        return true;
    }
    auto search = [&](const std::string &k, const std::string &q, const std::string &year, json::Value &store) {
        std::string query = "&language=" + cfg.lang + "&query=" + http::url_encode(q);
        if (!year.empty()) query += "&year=" + year;
        return tmdb_get(cfg.tmdb_key, "/search/" + k, query, store);
    };
    json::Value store;
    std::vector<const json::Value *> results;
    if (!search(kind, title, item.series ? "" : fyear, store)) return false;
    results = tmdb_search(cfg, store, kind.c_str());
    if (results.empty() && !fyear.empty()) {
        if (!search(kind, title, "", store)) return false;
        results = tmdb_search(cfg, store, kind.c_str());
    }
    if (results.empty()) {
        // ohne Klammerzusatz
        std::string bare;
        int depth = 0;
        for (char c : title) {
            if (c == '(') depth++;
            else if (c == ')') depth = std::max(0, depth - 1);
            else if (!depth) bare += c;
        }
        while (bare.find("  ") != std::string::npos) bare.replace(bare.find("  "), 2, " ");
        while (!bare.empty() && bare.back() == ' ') bare.pop_back();
        if (!bare.empty() && bare != title) {
            if (!search(kind, bare, "", store)) return false;
            results = tmdb_search(cfg, store, kind.c_str());
        }
    }
    if (results.empty()) {
        if (!search("multi", title, "", store)) return false;
        results = tmdb_search(cfg, store, kind.c_str());
    }
    if (results.empty()) {
        if (item.year.empty()) item.year = fyear;
        return true;
    }
    apply_meta(item, *results[0], fyear);
    return true;
}

// --- JSON (Cache) -------------------------------------------------------------------

json::Value to_json(const Item &i) {
    json::Value v = json::Value::object();
    v.set("path", json::Value::string(i.path));
    v.set("name", json::Value::string(i.name));
    v.set("series", json::Value::boolean_(i.series));
    v.set("mod", json::Value::number((double)i.modified));
    if (!i.poster.empty()) v.set("poster", json::Value::string(i.poster));
    if (!i.backdrop.empty()) v.set("backdrop", json::Value::string(i.backdrop));
    if (!i.overview.empty()) v.set("overview", json::Value::string(i.overview));
    if (!i.year.empty()) v.set("year", json::Value::string(i.year));
    if (!i.genres.empty()) v.set("genres", json::Value::string(i.genres));
    if (i.rating > 0) v.set("rating", json::Value::number(i.rating));
    if (i.runtime > 0) v.set("runtime", json::Value::number(i.runtime));
    if (i.tmdb_id > 0) v.set("tmdb", json::Value::number(i.tmdb_id));
    if (!i.video.empty()) v.set("video", json::Value::string(i.video));
    if (i.video_size > 0) v.set("size", json::Value::number((double)i.video_size));
    v.set("meta", json::Value::boolean_(i.meta));
    if (i.manual) v.set("manual", json::Value::boolean_(true));
    if (i.tried > 0) v.set("tried", json::Value::number((double)i.tried));
    return v;
}

Item from_json(const json::Value &v) {
    Item i;
    i.path = v["path"].str();
    i.name = v["name"].str();
    i.series = v["series"].boolean();
    i.modified = v["mod"].integer();
    i.poster = v["poster"].str();
    i.backdrop = v["backdrop"].str();
    i.overview = v["overview"].str();
    i.year = v["year"].str();
    i.genres = v["genres"].str();
    i.rating = v["rating"].num();
    i.runtime = (int)v["runtime"].integer();
    i.tmdb_id = (int)v["tmdb"].integer();
    i.video = v["video"].str();
    i.video_size = v["size"].integer();
    i.meta = v["meta"].boolean();
    i.manual = v["manual"].boolean();
    i.tried = v["tried"].integer();
    return i;
}

// Parallel arbeiten (Ordner einlesen): n Aufgaben auf k Threads.
void parallel_for(int n, int k, std::function<void(int)> fn) {
    struct Shared {
        std::atomic<int> next{0};
        std::atomic<int> running{0};
        jobs::Mutex m;
        jobs::Cond c;
        int n;
        std::function<void(int)> fn;
    };
    auto sh = std::make_shared<Shared>();
    sh->n = n;
    sh->fn = std::move(fn);
    k = std::max(1, std::min(k, n));
    sh->running = k;
    struct Arg {
        std::shared_ptr<Shared> sh;
    };
    for (int t = 0; t < k; t++) {
        jobs::spawn(
            [](void *p) -> void * {
                std::unique_ptr<Arg> a((Arg *)p);
                for (int i; (i = a->sh->next++) < a->sh->n;) a->sh->fn(i);
                jobs::Lock l(a->sh->m);
                if (--a->sh->running == 0) a->sh->c.broadcast();
                return nullptr;
            },
            new Arg{sh}, 1024 * 1024);
    }
    jobs::Lock l(sh->m);
    while (sh->running > 0) sh->c.wait(sh->m);
}

}  // namespace

// --- Item -----------------------------------------------------------------------------

std::string Item::title() const { return titles::clean(name); }

// --- Library ----------------------------------------------------------------------------

void Library::load() {
    std::string s;
    json::Value v;
    if (pk::read_file(pk::data_path("config.json"), s) && json::parse(s, v)) {
        cfg.user = v["user"].str();
        cfg.pass = v["pass"].str();
        cfg.tmdb_key = v["tmdb_key"].str();
        cfg.lang = v["lang"].str("de-DE");
        cfg.webdav = v["webdav"].str(cfg.webdav);
        cfg.coverflow = v["coverflow"].boolean();
    }
    if (cfg.tmdb_key.empty()) cfg.tmdb_key = HIFLIX_TMDB_KEY;
    if (pk::read_file(pk::data_path("library.json"), s) && json::parse(s, v)) {
        cached_at = v["at"].integer();
        for (auto &m : v["movies"].arr) movies.push_back(from_json(m));
        for (auto &m : v["series"].arr) series.push_back(from_json(m));
    }
    if (pk::read_file(pk::data_path("progress.json"), s) && json::parse(s, v)) {
        for (auto &kv : v.obj) {
            Progress p;
            p.pos = kv.second["pos"].num();
            p.dur = kv.second["dur"].num();
            p.at = kv.second["at"].integer();
            progress[kv.first] = p;
        }
    }
    if (pk::read_file(pk::data_path("overrides.json"), s) && json::parse(s, v))
        for (auto &kv : v.obj) overrides_[kv.first] = (int)kv.second.integer();
    pk::log("Bibliothek: %zu Filme, %zu Serien aus dem Cache, %zu Zuordnungen von Hand", movies.size(), series.size(),
            overrides_.size());
}

void Library::save_config() {
    json::Value v = json::Value::object();
    v.set("user", json::Value::string(cfg.user));
    v.set("pass", json::Value::string(cfg.pass));
    std::string key = cfg.tmdb_key == HIFLIX_TMDB_KEY ? "" : cfg.tmdb_key;
    v.set("tmdb_key", json::Value::string(key));
    v.set("lang", json::Value::string(cfg.lang));
    v.set("webdav", json::Value::string(cfg.webdav));
    v.set("coverflow", json::Value::boolean_(cfg.coverflow));
    pk::write_file(pk::data_path("config.json"), json::write(v));
}

void Library::save_cache() {
    json::Value v = json::Value::object();
    v.set("at", json::Value::number((double)cached_at));
    json::Value m = json::Value::array(), se = json::Value::array();
    for (auto &i : movies) m.push(to_json(i));
    for (auto &i : series) se.push(to_json(i));
    v.set("movies", std::move(m));
    v.set("series", std::move(se));
    pk::write_file(pk::data_path("library.json"), json::write(v));
}

void Library::save_overrides() {
    json::Value v = json::Value::object();
    for (auto &kv : overrides_) v.set(kv.first, json::Value::number(kv.second));
    pk::write_file(pk::data_path("overrides.json"), json::write(v));
}

void Library::save_progress() {
    json::Value v = json::Value::object();
    for (auto &kv : progress) {
        json::Value p = json::Value::object();
        p.set("pos", json::Value::number(kv.second.pos));
        p.set("dur", json::Value::number(kv.second.dur));
        p.set("at", json::Value::number((double)kv.second.at));
        v.set(kv.first, std::move(p));
    }
    pk::write_file(pk::data_path("progress.json"), json::write(v));
}

std::string Library::url(const std::string &path) const {
    return cfg.webdav + "/" + http::url_encode(cfg.user) + encode_path(path);
}

std::vector<std::string> Library::auth_headers() const { return {http::basic_auth(cfg.user, cfg.pass)}; }

void Library::set_progress(const std::string &video, double pos, double dur) {
    Progress &p = progress[video];
    p.pos = pos;
    p.dur = dur;
    p.at = pk::unix_time();
    save_progress();
}

const Progress *Library::progress_for(const std::string &video) const {
    auto it = progress.find(video);
    return it == progress.end() ? nullptr : &it->second;
}

std::vector<std::pair<std::string, const Item *>> Library::continue_watching(size_t max) const {
    std::vector<std::pair<int64_t, std::pair<std::string, const Item *>>> all;
    for (auto &kv : progress) {
        const Progress &p = kv.second;
        if (p.pos < 60 || p.watched()) continue;
        const Item *owner = nullptr;
        for (auto &m : movies)
            if (m.video == kv.first) owner = &m;
        if (!owner)
            for (auto &s : series)
                if (kv.first.rfind(s.path + "/", 0) == 0) owner = &s;
        if (owner) all.push_back({p.at, {kv.first, owner}});
    }
    std::sort(all.begin(), all.end(), [](auto &a, auto &b) { return a.first > b.first; });
    std::vector<std::pair<std::string, const Item *>> out;
    for (auto &a : all) {
        if (out.size() >= max) break;
        out.push_back(a.second);
    }
    return out;
}

void Library::refresh(std::function<void()> done) {
    if (scanning || !cfg.configured()) {
        if (done) done();
        return;
    }
    scanning = true;
    status.clear();
    Config c = cfg;
    // bekannte Einträge (Metadaten behalten)
    auto known = std::make_shared<std::map<std::string, Item>>();
    for (auto &i : movies) (*known)[i.path] = i;
    for (auto &i : series) (*known)[i.path] = i;
    net::pool().post([this, c, known, done]() {
        std::string err;
        std::vector<Entry> root;
        std::string movies_path, series_path;
        if (list_dir(c, "/", root, err)) {
            for (auto &e : root) {
                if (!e.dir) continue;
                std::string l = e.name;
                std::transform(l.begin(), l.end(), l.begin(), ::tolower);
                if (l == "pigflix") {
                    std::vector<Entry> sub;
                    if (list_dir(c, e.path, sub, err))
                        for (auto &s : sub) {
                            std::string sl = s.name;
                            std::transform(sl.begin(), sl.end(), sl.begin(), ::tolower);
                            if (s.dir && (sl == "filme" || sl == "movies") && movies_path.empty()) movies_path = s.path;
                            if (s.dir && (sl == "serien" || sl == "series") && series_path.empty()) series_path = s.path;
                        }
                }
            }
            for (auto &e : root) {
                std::string l = e.name;
                std::transform(l.begin(), l.end(), l.begin(), ::tolower);
                if (e.dir && (l == "filme" || l == "movies") && movies_path.empty()) movies_path = e.path;
                if (e.dir && (l == "serien" || l == "series") && series_path.empty()) series_path = e.path;
            }
        }
        auto new_movies = std::make_shared<std::vector<Item>>();
        auto new_series = std::make_shared<std::vector<Item>>();
        if (err.empty() && movies_path.empty() && series_path.empty())
            err = "Keine Ordner \"Filme\" oder \"Serien\" gefunden (erwartet unter /Pigflix).";
        if (err.empty() && !movies_path.empty()) {
            std::vector<Entry> entries;
            if (list_dir(c, movies_path, entries, err)) {
                for (auto &e : entries) {
                    if (e.dir || !titles::is_video(e.name)) continue;
                    Item it = known->count(e.path) ? (*known)[e.path] : Item{};
                    it.path = e.path;
                    it.name = e.name;
                    it.series = false;
                    it.modified = e.modified ? e.modified : it.modified;
                    it.video = e.path;
                    it.video_size = e.size;
                    new_movies->push_back(it);
                }
                std::vector<Entry> dirs;
                for (auto &e : entries)
                    if (e.dir) dirs.push_back(e);
                std::vector<std::vector<Entry>> lists(dirs.size());
                parallel_for((int)dirs.size(), 6, [&](int i) {
                    std::string e2;
                    list_dir(c, dirs[i].path, lists[i], e2);
                });
                for (size_t i = 0; i < dirs.size(); i++) {
                    std::vector<Entry> vids;
                    for (auto &x : lists[i])
                        if (!x.dir && titles::is_video(x.name)) vids.push_back(x);
                    if (vids.size() != 1) continue;  // leer oder Sammlung
                    Item it = known->count(dirs[i].path) ? (*known)[dirs[i].path] : Item{};
                    it.path = dirs[i].path;
                    it.name = dirs[i].name;
                    it.series = false;
                    it.modified = vids[0].modified ? vids[0].modified : dirs[i].modified;
                    it.video = vids[0].path;
                    it.video_size = vids[0].size;
                    new_movies->push_back(it);
                }
            }
        }
        if (err.empty() && !series_path.empty()) {
            std::vector<Entry> entries;
            if (list_dir(c, series_path, entries, err)) {
                for (auto &e : entries) {
                    if (!e.dir) continue;
                    Item it = known->count(e.path) ? (*known)[e.path] : Item{};
                    it.path = e.path;
                    it.name = e.name;
                    it.series = true;
                    if (e.modified > it.modified) it.modified = e.modified;
                    new_series->push_back(it);
                }
            }
        }
        jobs::post_main([this, err, new_movies, new_series, done]() {
            scanning = false;
            status = err;
            if (err.empty()) {
                movies = std::move(*new_movies);
                series = std::move(*new_series);
                cached_at = pk::unix_time();
                save_cache();
                pk::log("Scan: %zu Filme, %zu Serien", movies.size(), series.size());
                fill_meta();
            } else {
                pk::log("Scan fehlgeschlagen: %s", err.c_str());
            }
            if (done) done();
        });
    });
}

void Library::fill_meta() {
    if (cfg.tmdb_key.empty()) return;
    const int64_t now = pk::unix_time();
    std::vector<Item> todo;
    for (auto *list : {&movies, &series})
        for (auto &i : *list) {
            auto ov = overrides_.find(i.path);
            bool forced_stale = ov != overrides_.end() && i.tmdb_id != ov->second;
            if (!forced_stale && i.meta && !i.poster.empty()) continue;
            if (!forced_stale && i.meta && i.tried > 0 && now - i.tried < 7 * 86400) continue;
            todo.push_back(i);
        }
    if (todo.empty()) return;
    pk::log("TMDB: %zu Einträge nachschlagen", todo.size());
    Config c = cfg;
    auto items = std::make_shared<std::vector<Item>>(std::move(todo));
    auto ov = std::make_shared<std::map<std::string, int>>(overrides_);
    net::pool().post([this, c, items, now, ov]() {
        int count = 0;
        for (Item &it : *items) {
            Item copy = it;
            copy.tried = now;
            auto f = ov->find(copy.path);
            if (!lookup(c, copy, f == ov->end() ? 0 : f->second)) continue;  // Netzfehler: beim nächsten Mal
            copy.meta = true;
            count++;
            jobs::post_main([this, copy, count]() {
                for (auto *list : {&movies, &series})
                    for (auto &i : *list)
                        if (i.path == copy.path) {
                            i.poster = copy.poster;
                            i.backdrop = copy.backdrop;
                            i.overview = copy.overview;
                            i.year = copy.year;
                            i.rating = copy.rating;
                            i.genres = copy.genres;
                            i.tmdb_id = copy.tmdb_id;
                            i.manual = copy.manual;
                            if (copy.runtime > 0) i.runtime = copy.runtime;
                            i.meta = true;
                            i.tried = copy.tried;
                        }
                if (count % 20 == 0) save_cache();
            });
        }
        jobs::post_main([this]() { save_cache(); });
    });
}

void Library::seasons(const Item &item, std::function<void(std::vector<Season>, std::string)> done) {
    Config c = cfg;
    Item it = item;
    net::pool().post([c, it, done]() {
        std::string err;
        std::vector<Entry> entries;
        std::vector<Season> out;
        if (list_dir(c, it.path, entries, err)) {
            std::vector<Entry> dirs, loose;
            for (auto &e : entries) {
                if (e.dir) dirs.push_back(e);
                else if (titles::is_video(e.name)) loose.push_back(e);
            }
            std::sort(dirs.begin(), dirs.end(), [](const Entry &a, const Entry &b) {
                return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
            });
            std::vector<std::vector<Entry>> lists(dirs.size());
            parallel_for((int)dirs.size(), 4, [&](int i) {
                std::string e2;
                list_dir(c, dirs[i].path, lists[i], e2);
            });
            for (size_t i = 0; i < dirs.size(); i++) {
                Season s;
                s.name = dirs[i].name;
                s.path = dirs[i].path;
                int n = titles::season(dirs[i].name);
                s.number = n >= 0 ? n : (int)i + 1;
                for (auto &f : lists[i]) {
                    if (f.dir || !titles::is_video(f.name)) continue;
                    s.episodes.push_back(Episode{f.name, f.path, f.size, titles::episode(f.name)});
                }
                std::sort(s.episodes.begin(), s.episodes.end(),
                          [](const Episode &a, const Episode &b) { return a.number < b.number; });
                if (!s.episodes.empty()) out.push_back(s);
            }
            if (out.empty() && !loose.empty()) {
                Season s;
                s.name = "Staffel 1";
                s.path = it.path;
                s.number = 1;
                for (auto &f : loose) s.episodes.push_back(Episode{f.name, f.path, f.size, titles::episode(f.name)});
                std::sort(s.episodes.begin(), s.episodes.end(),
                          [](const Episode &a, const Episode &b) { return a.number < b.number; });
                out.push_back(s);
            }
            std::sort(out.begin(), out.end(), [](const Season &a, const Season &b) { return a.number < b.number; });
            // Folgentitel von TMDB
            if (it.tmdb_id > 0 && !c.tmdb_key.empty()) {
                for (auto &s : out) {
                    json::Value v;
                    if (!tmdb_get(c.tmdb_key, "/tv/" + std::to_string(it.tmdb_id) + "/season/" + std::to_string(s.number),
                                  "&language=" + c.lang, v))
                        continue;
                    for (auto &ep : v["episodes"].arr) {
                        int num = (int)ep["episode_number"].integer();
                        for (auto &e : s.episodes)
                            if (e.number == num) {
                                e.title = ep["name"].str();
                                e.overview = ep["overview"].str();
                                e.still = ep["still_path"].str();
                                e.runtime = (int)ep["runtime"].integer();
                                e.air_date = ep["air_date"].str();
                            }
                    }
                }
            }
        }
        jobs::post_main([done, out, err]() { done(out, err); });
    });
}

void check_login(const Config &cfg, std::function<void(std::string)> done) {
    Config c = cfg;
    net::pool().post([c, done]() {
        std::vector<Entry> e;
        std::string err;
        list_dir(c, "/", e, err);
        jobs::post_main([done, err]() { done(err); });
    });
}

// --- Zusatzinfos, Suche, Zuordnung --------------------------------------------------------

namespace {

json::Value details_to_json(const Details &d) {
    json::Value v = json::Value::object();
    v.set("tagline", json::Value::string(d.tagline));
    v.set("cert", json::Value::string(d.certification));
    v.set("director", json::Value::string(d.director));
    v.set("original", json::Value::string(d.original_title));
    v.set("status", json::Value::string(d.status));
    v.set("genres", json::Value::string(d.genres));
    v.set("runtime", json::Value::number(d.runtime));
    v.set("seasons", json::Value::number(d.seasons));
    v.set("episodes", json::Value::number(d.episodes));
    json::Value c = json::Value::array();
    for (auto &m : d.cast) {
        json::Value x = json::Value::object();
        x.set("n", json::Value::string(m.name));
        x.set("r", json::Value::string(m.role));
        x.set("p", json::Value::string(m.photo));
        x.set("i", json::Value::number(m.id));
        c.push(std::move(x));
    }
    v.set("cast", std::move(c));
    return v;
}

Details details_from_json(const json::Value &v) {
    Details d;
    d.tagline = v["tagline"].str();
    d.certification = v["cert"].str();
    d.director = v["director"].str();
    d.original_title = v["original"].str();
    d.status = v["status"].str();
    d.genres = v["genres"].str();
    d.runtime = (int)v["runtime"].integer();
    d.seasons = (int)v["seasons"].integer();
    d.episodes = (int)v["episodes"].integer();
    for (auto &x : v["cast"].arr) d.cast.push_back({x["n"].str(), x["r"].str(), x["p"].str(), (int)x["i"].integer()});
    return d;
}

// TMDB-Antwort (mit credits + Altersfreigaben) auswerten
Details parse_details(const json::Value &m, bool series) {
    Details d;
    d.tagline = m["tagline"].str();
    d.original_title = m[series ? "original_name" : "original_title"].str();
    std::string title = m[series ? "name" : "title"].str();
    if (d.original_title == title) d.original_title.clear();
    for (auto &g : m["genres"].arr) d.genres += (d.genres.empty() ? "" : ", ") + g["name"].str();
    if (series) {
        if (!m["episode_run_time"].arr.empty()) d.runtime = (int)m["episode_run_time"].arr[0].integer();
        d.seasons = (int)m["number_of_seasons"].integer();
        d.episodes = (int)m["number_of_episodes"].integer();
        std::string st = m["status"].str();
        d.status = st == "Ended" ? "Beendet" : st == "Returning Series" ? "Wird fortgesetzt" : st == "Canceled" ? "Abgesetzt" : "";
        for (auto &c : m["created_by"].arr) d.director += (d.director.empty() ? "" : ", ") + c["name"].str();
        for (auto &r : m["content_ratings"]["results"].arr)
            if (r["iso_3166_1"].str() == "DE") d.certification = r["rating"].str();
    } else {
        d.runtime = (int)m["runtime"].integer();
        for (auto &c : m["credits"]["crew"].arr)
            if (c["job"].str() == "Director") d.director += (d.director.empty() ? "" : ", ") + c["name"].str();
        for (auto &r : m["release_dates"]["results"].arr)
            if (r["iso_3166_1"].str() == "DE")
                for (auto &rd : r["release_dates"].arr)
                    if (!rd["certification"].str().empty()) {
                        d.certification = rd["certification"].str();
                        break;
                    }
    }
    // Serien: Besetzung über alle Staffeln (nach Zahl der Folgen sortiert)
    const json::Value &agg = m["aggregate_credits"]["cast"];
    for (auto &c : agg.arr.empty() ? m["credits"]["cast"].arr : agg.arr) {
        if (d.cast.size() >= 16) break;
        std::string role = c["character"].str();
        if (role.empty() && !c["roles"].arr.empty()) role = c["roles"].arr[0]["character"].str();
        d.cast.push_back({c["name"].str(), role, c["profile_path"].str(), (int)c["id"].integer()});
    }
    return d;
}

}  // namespace

void Library::details(const Item &item, std::function<void(const Details &, bool)> done) {
    if (item.tmdb_id <= 0 || cfg.tmdb_key.empty()) {
        done(Details{}, false);
        return;
    }
    const std::string kind = item.series ? "tv" : "movie";
    const std::string key = kind + "/" + std::to_string(item.tmdb_id);
    auto it = details_.find(key);
    if (it != details_.end()) {
        done(it->second, true);
        return;
    }
    const std::string file = pk::data_path("details/" + kind + "_" + std::to_string(item.tmdb_id) + ".json");
    std::string s;
    json::Value v;
    // Älter als 30 Tage oder ohne Personen-IDs (vor 1.13): neu holen
    if (pk::read_file(file, s) && json::parse(s, v) && pk::unix_time() - v["at"].integer() < 30 * 86400 &&
        v["v"].integer() >= 2) {
        details_[key] = details_from_json(v);
        done(details_[key], true);
        return;
    }
    Config c = cfg;
    bool series = item.series;
    int id = item.tmdb_id;
    net::pool().post([this, c, kind, key, file, series, id, done]() {
        json::Value m;
        std::string extra = series ? "credits,aggregate_credits,content_ratings" : "credits,release_dates";
        bool ok = tmdb_get(c.tmdb_key, "/" + kind + "/" + std::to_string(id),
                           "&language=" + c.lang + "&append_to_response=" + extra, m);
        Details d = ok ? parse_details(m, series) : Details{};
        jobs::post_main([this, key, file, d, ok, done]() {
            if (ok) {
                details_[key] = d;
                json::Value v = details_to_json(d);
                v.set("at", json::Value::number((double)pk::unix_time()));
                v.set("v", json::Value::number(2));  // Format: Personen-IDs, Serienbesetzung gesamt
                pk::make_dirs(pk::data_path("details"));
                pk::write_file(file, json::write(v));
            }
            done(d, ok);
        });
    });
}

void Library::search(bool series, const std::string &query,
                     std::function<void(std::vector<SearchHit>, std::string)> done) {
    Config c = cfg;
    net::pool().post([c, series, query, done]() {
        json::Value v;
        std::vector<SearchHit> hits;
        std::string err;
        // Jahr am Ende ("Heat 1995") als Filter nutzen
        std::string q = query, year;
        if (q.size() > 5 && q[q.size() - 5] == ' ' && isdigit((unsigned char)q.back()) &&
            atoi(q.substr(q.size() - 4).c_str()) > 1880) {
            year = q.substr(q.size() - 4);
            q = q.substr(0, q.size() - 5);
        }
        std::string extra = "&language=" + c.lang + "&query=" + http::url_encode(q);
        if (!year.empty()) extra += series ? "&first_air_date_year=" + year : "&year=" + year;
        if (!tmdb_get(c.tmdb_key, std::string("/search/") + (series ? "tv" : "movie"), extra, v)) {
            err = "TMDB nicht erreichbar";
        } else {
            for (auto &m : v["results"].arr) {
                SearchHit h;
                h.id = (int)m["id"].integer();
                h.title = m[series ? "name" : "title"].str();
                std::string date = m[series ? "first_air_date" : "release_date"].str();
                h.year = date.size() >= 4 ? date.substr(0, 4) : "";
                h.poster = m["poster_path"].str();
                h.overview = m["overview"].str();
                if (h.id > 0) hits.push_back(h);
                if (hits.size() >= 20) break;
            }
        }
        jobs::post_main([done, hits, err]() { done(hits, err); });
    });
}

void Library::assign(const std::string &path, bool is_series, int tmdb_id, std::function<void(std::string)> done) {
    Item probe;
    for (auto *list : {&movies, &series})
        for (auto &i : *list)
            if (i.path == path) probe = i;
    if (probe.path.empty()) {
        done("Eintrag nicht gefunden");
        return;
    }
    probe.series = is_series;
    Config c = cfg;
    net::pool().post([this, c, probe, tmdb_id, done]() {
        Item copy = probe;
        bool ok = lookup(c, copy, tmdb_id);
        jobs::post_main([this, copy, ok, tmdb_id, done]() {
            if (!ok) {
                done("TMDB nicht erreichbar");
                return;
            }
            overrides_[copy.path] = tmdb_id;
            save_overrides();
            for (auto *list : {&movies, &this->series})
                for (auto &i : *list)
                    if (i.path == copy.path) {
                        Item keep = i;
                        i = copy;
                        i.video = keep.video;
                        i.video_size = keep.video_size;
                        i.modified = keep.modified;
                        i.meta = true;
                        i.tried = pk::unix_time();
                    }
            save_cache();
            pk::log("Zuordnung: %s -> %d", copy.path.c_str(), tmdb_id);
            done("");
        });
    });
}

void Library::person(int id, std::function<void(const PersonInfo &, bool)> done) {
    Config c = cfg;
    net::pool().post([c, id, done]() {
        json::Value m;
        PersonInfo p;
        bool ok = tmdb_get(c.tmdb_key, "/person/" + std::to_string(id),
                           "&language=" + c.lang + "&append_to_response=combined_credits", m);
        if (ok) {
            p.name = m["name"].str();
            p.photo = m["profile_path"].str();
            p.bio = m["biography"].str();
            p.birthday = m["birthday"].str();
            p.deathday = m["deathday"].str();
            p.place = m["place_of_birth"].str();
            std::string dep = m["known_for_department"].str();
            p.known_for = dep == "Acting" ? "Schauspiel" : dep == "Directing" ? "Regie" : dep == "Writing" ? "Drehbuch" : dep;
            for (const char *part : {"cast", "crew"})
                for (auto &cr : m["combined_credits"][part].arr) {
                    bool tv = cr["media_type"].str() == "tv";
                    p.credits.push_back({tv, (int)cr["id"].integer()});
                }
            if (p.bio.empty()) {  // keine deutsche Biografie: englische
                json::Value en;
                if (tmdb_get(c.tmdb_key, "/person/" + std::to_string(id), "&language=en-US", en)) p.bio = en["biography"].str();
            }
        }
        jobs::post_main([done, p, ok]() { done(p, ok); });
    });
}

void Library::related(const Item &item, std::function<void(std::vector<std::pair<bool, int>>)> done) {
    Config c = cfg;
    bool tv = item.series;
    int id = item.tmdb_id;
    net::pool().post([c, tv, id, done]() {
        std::vector<std::pair<bool, int>> out;
        if (id > 0)
            for (const char *what : {"recommendations", "similar"})
                for (int page = 1; page <= 2; page++) {
                    json::Value m;
                    if (!tmdb_get(c.tmdb_key, std::string(tv ? "/tv/" : "/movie/") + std::to_string(id) + "/" + what,
                                  "&language=" + c.lang + "&page=" + std::to_string(page), m))
                        break;
                    for (auto &r : m["results"].arr) out.push_back({tv, (int)r["id"].integer()});
                    if (m["total_pages"].integer() <= page) break;
                }
        jobs::post_main([done, out]() { done(out); });
    });
}
