// PS4: HTTP über libSceHttp mit System-TLS. Verbindung je Client und Host
// wird offen gehalten (Keep-Alive), damit Range-Lesen beim Streaming nicht
// jedes Mal einen neuen TLS-Handshake braucht.
#include "../src/http.h"
#include "../src/pk.h"

#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// In den OpenOrbis-Headern nur als void f() deklariert:
extern "C" int32_t pk_http_set_auto_redirect(int32_t id, int32_t enable) __asm__("sceHttpSetAutoRedirect");
extern "C" int32_t pk_http_set_recv_timeout(int32_t id, uint32_t usec) __asm__("sceHttpSetRecvTimeOut");
extern "C" int32_t pk_http_set_auth_enabled(int32_t id, int32_t enable) __asm__("sceHttpSetAuthEnabled");

namespace http {

namespace {

int g_ctx = -1;
const char *UA = "ps4kit/1.0 (PlayStation 4)";

std::string describe(int32_t code) {
    char buf[96];
    switch ((uint32_t)code) {
    case 0x80431075: return "TLS-Verbindung fehlgeschlagen (Zertifikat)";
    case 0x80431076: return "HTTP-Thread-Stack zu klein";
    case 0x80431022: return "HTTP-Speicher voll";
    case 0x80431068: return "Zeitüberschreitung";
    default: snprintf(buf, sizeof buf, "Netzwerkfehler 0x%08X", (uint32_t)code); return buf;
    }
}

std::string origin_of(const std::string &url) {
    size_t s = url.find("://");
    size_t e = url.find('/', s == std::string::npos ? 0 : s + 3);
    return e == std::string::npos ? url : url.substr(0, e);
}

void parse_headers(const char *raw, size_t len, std::map<std::string, std::string> &out) {
    std::string h(raw, len);
    size_t pos = 0;
    while (pos < h.size()) {
        size_t eol = h.find('\n', pos);
        if (eol == std::string::npos) eol = h.size();
        std::string line = h.substr(pos, eol - pos);
        pos = eol + 1;
        size_t c = line.find(':');
        if (c == std::string::npos) continue;
        std::string name = line.substr(0, c), val = line.substr(c + 1);
        for (char &ch : name) ch = (char)tolower((unsigned char)ch);
        while (!val.empty() && (val[0] == ' ' || val[0] == '\t')) val.erase(0, 1);
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) val.pop_back();
        out[name] = val;
    }
}

}  // namespace

bool init() {
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
    sceNetInit();
    int pool = sceNetPoolCreate("pk_net", 256 * 1024, 0);
    int ssl = sceSslInit(1024 * 1024);
    g_ctx = sceHttpInit(pool, ssl, 2 * 1024 * 1024);
    pk::log("http: pool %d, ssl %d, ctx %d", pool, ssl, g_ctx);
    return pool >= 0 && ssl >= 0 && g_ctx >= 0;
}

struct Client::Impl {
    int tpl = -1;
    int conn = -1;
    std::string origin;
    std::vector<char> chunk = std::vector<char>(64 * 1024);

    ~Impl() { close(); }

    void close() {
        if (conn >= 0) sceHttpDeleteConnection(conn);
        conn = -1;
        origin.clear();
    }

    bool ensure(const std::string &url, bool follow, int timeout_s, std::string &err) {
        if (tpl < 0) {
            tpl = sceHttpCreateTemplate(g_ctx, UA, ORBIS_HTTP_VERSION_1_1, 1);
            if (tpl < 0) {
                err = describe(tpl);
                return false;
            }
            pk_http_set_auth_enabled(tpl, 0);  // Authorization schicken wir selbst
            sceHttpSetConnectTimeOut(tpl, 15 * 1000 * 1000);
        }
        pk_http_set_auto_redirect(tpl, follow ? 1 : 0);
        pk_http_set_recv_timeout(tpl, (uint32_t)timeout_s * 1000 * 1000);
        std::string o = origin_of(url);
        if (conn >= 0 && o == origin) return true;
        close();
        conn = sceHttpCreateConnectionWithURL(tpl, url.c_str(), 1);
        if (conn < 0) {
            err = describe(conn);
            conn = -1;
            return false;
        }
        origin = o;
        return true;
    }
};

Client::Client() : impl_(new Impl) {}

Client::~Client() {
    if (impl_->tpl >= 0) {
        impl_->close();
        sceHttpDeleteTemplate(impl_->tpl);
    }
    delete impl_;
}

bool Client::send(const Request &req, Response &res) {
    res = Response{};
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!impl_->ensure(req.url, req.follow_redirects, req.timeout_s, res.error)) return false;
        int r = sceHttpCreateRequestWithURL2(impl_->conn, req.method.c_str(), req.url.c_str(), req.body.size());
        if (r < 0) {
            res.error = describe(r);
            impl_->close();
            continue;  // Verbindung neu aufbauen
        }
        for (const std::string &h : req.headers) {
            size_t c = h.find(':');
            if (c == std::string::npos) continue;
            std::string v = h.substr(c + 1);
            v.erase(0, v.find_first_not_of(' '));
            sceHttpAddRequestHeader(r, h.substr(0, c).c_str(), v.c_str(), 0);
        }
        int rc = sceHttpSendRequest(r, req.body.empty() ? nullptr : req.body.data(), req.body.size());
        int32_t status = 0;
        if (rc >= 0) rc = sceHttpGetStatusCode(r, &status);
        if (rc < 0) {
            res.error = describe(rc);
            sceHttpDeleteRequest(r);
            impl_->close();
            if (attempt == 0) continue;  // Keep-Alive-Verbindung war wohl zu
            return false;
        }
        res.status = status;
        char *raw = nullptr;
        size_t raw_len = 0;
        if (sceHttpGetAllResponseHeaders(r, &raw, &raw_len) >= 0 && raw) parse_headers(raw, raw_len, res.headers);
        if (req.method != "HEAD") {
            for (;;) {
                int n = sceHttpReadData(r, impl_->chunk.data(), (uint32_t)impl_->chunk.size());
                if (n < 0) {
                    res.error = describe(n);
                    res.status = 0;
                    break;
                }
                if (n == 0) break;
                if (res.body.size() + (size_t)n > req.max_body) {
                    res.error = "Antwort zu groß";
                    res.status = 0;
                    break;
                }
                res.body.append(impl_->chunk.data(), (size_t)n);
            }
        }
        sceHttpDeleteRequest(r);
        if (res.status == 0) impl_->close();
        return res.status != 0;
    }
    return false;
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
    if (res.status == 200 && offset > 0) {
        if (offset >= res.body.size()) res.body.clear();
        else res.body = res.body.substr(offset, len);
    }
    out.swap(res.body);
    return true;
}

}  // namespace http
