// PC: HTTP über libcurl, zur Laufzeit geladen (keine Entwicklungs-Header nötig).
#include "../src/http.h"
#include "../src/pk.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

namespace http {

namespace {

typedef void CURL;
struct curl_slist;
typedef int CURLcode;

// Werte aus curl.h (stabil seit Jahren)
enum : int {
    O_WRITEDATA = 10001,
    O_URL = 10002,
    O_POSTFIELDS = 10015,
    O_USERAGENT = 10018,
    O_HTTPHEADER = 10023,
    O_HEADERDATA = 10029,
    O_CUSTOMREQUEST = 10036,
    O_WRITEFUNCTION = 20011,
    O_HEADERFUNCTION = 20079,
    O_TIMEOUT = 13,
    O_NOBODY = 44,
    O_FOLLOWLOCATION = 52,
    O_POSTFIELDSIZE = 60,
    O_CONNECTTIMEOUT = 78,
    O_NOSIGNAL = 99,
};
constexpr int INFO_RESPONSE_CODE = 0x200002;

struct Api {
    CURLcode (*global_init)(long);
    CURL *(*easy_init)();
    CURLcode (*easy_setopt)(CURL *, int, ...);
    CURLcode (*easy_perform)(CURL *);
    CURLcode (*easy_getinfo)(CURL *, int, ...);
    void (*easy_cleanup)(CURL *);
    void (*easy_reset)(CURL *);
    const char *(*easy_strerror)(CURLcode);
    curl_slist *(*slist_append)(curl_slist *, const char *);
    void (*slist_free_all)(curl_slist *);
} g;
bool g_ok = false;

template <typename T>
bool sym(void *lib, const char *name, T &out) {
    out = (T)dlsym(lib, name);
    return out != nullptr;
}

struct Sink {
    std::string *body;
    std::map<std::string, std::string> *headers;
    size_t max;
    bool overflow = false;
};

size_t on_body(char *p, size_t s, size_t n, void *u) {
    Sink *k = (Sink *)u;
    if (k->body->size() + s * n > k->max) {
        k->overflow = true;
        return 0;
    }
    k->body->append(p, s * n);
    return s * n;
}

size_t on_header(char *p, size_t s, size_t n, void *u) {
    Sink *k = (Sink *)u;
    std::string line(p, s * n);
    if (line.rfind("HTTP/", 0) == 0) k->headers->clear();  // neue Antwort nach Weiterleitung
    size_t c = line.find(':');
    if (c != std::string::npos) {
        std::string name = line.substr(0, c), val = line.substr(c + 1);
        for (char &ch : name) ch = (char)tolower((unsigned char)ch);
        while (!val.empty() && (val[0] == ' ' || val[0] == '\t')) val.erase(0, 1);
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) val.pop_back();
        (*k->headers)[name] = val;
    }
    return s * n;
}

}  // namespace

bool init() {
    void *lib = dlopen("libcurl.so.4", RTLD_NOW);
    if (!lib) lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW);
    if (!lib) {
        pk::log("http: libcurl nicht gefunden");
        return false;
    }
    g_ok = sym(lib, "curl_global_init", g.global_init) && sym(lib, "curl_easy_init", g.easy_init) &&
           sym(lib, "curl_easy_setopt", g.easy_setopt) && sym(lib, "curl_easy_perform", g.easy_perform) &&
           sym(lib, "curl_easy_getinfo", g.easy_getinfo) && sym(lib, "curl_easy_cleanup", g.easy_cleanup) &&
           sym(lib, "curl_easy_reset", g.easy_reset) && sym(lib, "curl_easy_strerror", g.easy_strerror) &&
           sym(lib, "curl_slist_append", g.slist_append) && sym(lib, "curl_slist_free_all", g.slist_free_all);
    if (g_ok) g.global_init(3);
    return g_ok;
}

struct Client::Impl {
    CURL *curl = nullptr;
};

Client::Client() : impl_(new Impl) {
    if (g_ok) impl_->curl = g.easy_init();
}

Client::~Client() {
    if (impl_->curl) g.easy_cleanup(impl_->curl);
    delete impl_;
}

bool Client::send(const Request &req, Response &res) {
    res = Response{};
    CURL *c = impl_->curl;
    if (!c) {
        res.error = "kein HTTP";
        return false;
    }
    g.easy_reset(c);
    Sink sink{&res.body, &res.headers, req.max_body};
    curl_slist *hl = nullptr;
    for (const std::string &h : req.headers) hl = g.slist_append(hl, h.c_str());
    g.easy_setopt(c, O_URL, req.url.c_str());
    g.easy_setopt(c, O_USERAGENT, "ps4kit/1.0");
    g.easy_setopt(c, O_NOSIGNAL, 1L);
    g.easy_setopt(c, O_TIMEOUT, (long)req.timeout_s);
    g.easy_setopt(c, O_CONNECTTIMEOUT, 15L);
    g.easy_setopt(c, O_FOLLOWLOCATION, req.follow_redirects ? 1L : 0L);
    g.easy_setopt(c, O_WRITEFUNCTION, on_body);
    g.easy_setopt(c, O_WRITEDATA, &sink);
    g.easy_setopt(c, O_HEADERFUNCTION, on_header);
    g.easy_setopt(c, O_HEADERDATA, &sink);
    if (hl) g.easy_setopt(c, O_HTTPHEADER, hl);
    if (req.method == "HEAD") g.easy_setopt(c, O_NOBODY, 1L);
    else if (req.method != "GET") g.easy_setopt(c, O_CUSTOMREQUEST, req.method.c_str());
    if (!req.body.empty()) {
        g.easy_setopt(c, O_POSTFIELDS, req.body.data());
        g.easy_setopt(c, O_POSTFIELDSIZE, (long)req.body.size());
    }
    CURLcode rc = g.easy_perform(c);
    long code = 0;
    g.easy_getinfo(c, INFO_RESPONSE_CODE, &code);
    if (hl) g.slist_free_all(hl);
    if (rc != 0) {
        res.error = sink.overflow ? "Antwort zu groß" : g.easy_strerror(rc);
        res.status = 0;
        return false;
    }
    res.status = (int)code;
    return true;
}

bool Client::get_range(const std::string &url, const std::vector<std::string> &headers, uint64_t offset,
                       uint64_t len, std::string &out, uint64_t *total, std::string &error) {
    Request req;
    req.url = url;
    req.headers = headers;
    char range[80];
    snprintf(range, sizeof range, "Range: bytes=%llu-%llu", (unsigned long long)offset,
             (unsigned long long)(offset + len - 1));
    req.headers.push_back(range);
    req.timeout_s = 60;
    req.max_body = len + 1024;
    Response res;
    if (!send(req, res)) {
        error = res.error;
        return false;
    }
    if (res.status != 206 && res.status != 200) {
        error = "HTTP " + std::to_string(res.status);
        return false;
    }
    if (total) {
        *total = 0;
        std::string cr = res.header("content-range");
        size_t slash = cr.find('/');
        if (slash != std::string::npos) *total = strtoull(cr.c_str() + slash + 1, nullptr, 10);
        else if (res.status == 200) *total = res.body.size();
    }
    if (res.status == 200 && offset > 0) {  // Server ignoriert Range
        if (offset >= res.body.size()) res.body.clear();
        else res.body = res.body.substr(offset, len);
    }
    out.swap(res.body);
    return true;
}

}  // namespace http
