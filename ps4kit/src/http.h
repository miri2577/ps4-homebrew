// HTTP(S)-Client: PS4 über libSceHttp (System-TLS), PC über libcurl (dlopen).
//
// Ein Client hält seine Verbindung offen (Keep-Alive) und darf nur von einem
// Thread zugleich benutzt werden. Auf der PS4 braucht der aufrufende Thread
// einen großen Stack (>= 512 KB), sonst scheitert TLS.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace http {

struct Request {
    std::string method = "GET";
    std::string url;
    std::vector<std::string> headers;  // "Name: Wert"
    std::string body;
    int timeout_s = 30;
    bool follow_redirects = true;
    size_t max_body = 64u * 1024 * 1024;
};

struct Response {
    int status = 0;  // 0 = Netzwerkfehler (siehe error)
    std::string body;
    std::map<std::string, std::string> headers;  // Namen klein geschrieben
    std::string error;
    bool ok() const { return status >= 200 && status < 300; }
    std::string header(const std::string &lower_name) const {
        auto it = headers.find(lower_name);
        return it == headers.end() ? std::string() : it->second;
    }
};

bool init();  // einmal beim Start

class Client {
public:
    Client();
    ~Client();
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    bool send(const Request &req, Response &res);

    // Range-Lesen für Streaming: liest [offset, offset+len) in out.
    // total bekommt die Gesamtgröße (aus Content-Range), falls bekannt.
    bool get_range(const std::string &url, const std::vector<std::string> &headers, uint64_t offset, uint64_t len,
                   std::string &out, uint64_t *total, std::string &error);

private:
    struct Impl;
    Impl *impl_;
};

// Hilfen
std::string base64(const std::string &in);
std::string basic_auth(const std::string &user, const std::string &pass);  // "Authorization: Basic ..."
std::string url_encode(const std::string &s, bool keep_slash = false);
std::string url_decode(const std::string &s);
// Für Log-Zeilen: Zugangsdaten entfernen.
std::string redact(const std::string &url);

}  // namespace http
