#include "titles.h"

#include <cctype>
#include <cstdio>
#include <regex>
#include <vector>

namespace titles {

namespace {

const std::regex &re(const char *pattern) {
    // Je Muster einmal übersetzen (std::regex ist teuer im Aufbau).
    static std::vector<std::pair<const char *, std::regex *>> cache;
    for (auto &c : cache)
        if (c.first == pattern) return *c.second;
    auto *r = new std::regex(pattern, std::regex::ECMAScript | std::regex::icase | std::regex::optimize);
    cache.emplace_back(pattern, r);
    return *r;
}

const char *VIDEO_EXT = R"(\.(mp4|mkv|avi|mov|wmv|flv|webm|m4v|ts|mpg|mpeg)$)";
const char *RELEASE_TAGS =
    R"(\b(German|English|Eng|DL|AC3|EAC3|DTS|AAC|FLAC|DD5 1|DD|1080p|720p|2160p|480p|4K|UHD|HDR|HDR10|DV|IMAX|)"
    R"(BluRay|Blu-Ray|BDRip|BRRip|DVDRip|WEB-?DL|WEB-?Rip|WEBRip|WEB|HDTV|AMZN|NF|DSNP|)"
    R"(x264|x265|H264|H265|H 264|H 265|AVC|HEVC|microHD|Remux|REPACK|PROPER|EXTENDED|UNCUT|DC|)"
    R"(FuN|RAIST|CONTRiBUTiON|HQXD|ZeroTwo|w00t)\b)";

}  // namespace

bool is_video(const std::string &name) { return std::regex_search(name, re(VIDEO_EXT)); }

std::string clean(const std::string &name) {
    std::string t = std::regex_replace(name, re(VIDEO_EXT), "");
    t = std::regex_replace(t, re(R"([._])"), " ");
    t = std::regex_replace(t, re(R"(^vs-)"), "");
    t = std::regex_replace(t, re(RELEASE_TAGS), "");
    // Jahr: zuerst in Klammern ("Blade Runner 2049 (2017)"), sonst nur die
    // letzte freistehende Jahreszahl samt allem danach ("Heat 1995 German ...").
    // PigFlix entfernt jede Jahreszahl und macht aus "Blade Runner 2049" "Blade Runner".
    std::smatch ym;
    if (std::regex_search(t, ym, re(R"([\(\[]((?:19|20)\d{2})[\)\]])"))) {
        t = std::regex_replace(t, re(R"(\s*[\(\[]((?:19|20)\d{2})[\)\]].*$)"), "");
    } else {
        std::regex bare = re(R"((^|\s)((?:19|20)\d{2})(?=\s|$))");
        size_t last = std::string::npos;
        for (auto it = std::sregex_iterator(t.begin(), t.end(), bare); it != std::sregex_iterator(); ++it)
            if (it->position(2) > 0) last = (size_t)it->position(2);
        if (last != std::string::npos) t = t.substr(0, last);
    }
    t = std::regex_replace(t, re(R"(([^\s])-[\w]+\s*$)"), "$1");  // Release-Gruppe "x264-RAiST"
    t = std::regex_replace(t, re(R"([\s-]+$)"), "");
    t = std::regex_replace(t, re(R"(\s{2,})"), " ");
    // trim
    size_t a = t.find_first_not_of(' '), b = t.find_last_not_of(' ');
    t = a == std::string::npos ? "" : t.substr(a, b - a + 1);
    // führende/abschließende Sonderzeichen (Umlaute zählen als Buchstaben)
    auto keep = [](unsigned char c) { return isalnum(c) || c >= 0x80; };
    size_t s = 0;
    while (s < t.size() && !keep((unsigned char)t[s])) s++;
    size_t e = t.size();
    while (e > s && !keep((unsigned char)t[e - 1]) && t[e - 1] != ')') e--;
    t = t.substr(s, e - s);
    return t.empty() ? name : t;
}

std::string year(const std::string &name) {
    std::smatch m;
    if (std::regex_search(name, m, re(R"([\(\[]((?:19|20)\d{2})[\)\]])"))) return m[1].str();
    std::string last;
    std::regex bare = re(R"((?:^|[\.\s_-])((?:19|20)\d{2})(?=[\.\s_-]|$))");
    for (auto it = std::sregex_iterator(name.begin(), name.end(), bare); it != std::sregex_iterator(); ++it)
        if (it->position(1) > 0) last = (*it)[1].str();
    return last;
}

int episode(const std::string &name) {
    std::smatch m;
    if (std::regex_search(name, m, re(R"([Ss]\d{1,2}[Ee](\d{1,3}))"))) return std::stoi(m[1].str());
    if (std::regex_search(name, m, re(R"((?:^|[^A-Za-z0-9])\d{1,2}x(\d{1,3})(?![0-9]))"))) return std::stoi(m[1].str());
    if (std::regex_search(name, m, re(R"((?:folge|episode|ep)[\s._-]*(\d{1,3})(?![0-9]))"))) return std::stoi(m[1].str());
    if (std::regex_search(name, m, re(R"((?:^|[^A-Za-z0-9])[Ee](\d{1,3})(?![0-9]))"))) return std::stoi(m[1].str());
    // erste freistehende Zahl, aber keine Auflösung/Codec/Jahr
    std::string n = std::regex_replace(name, re(R"(\d{3,4}p|[xh]\.?26[45]|(?:19|20)\d{2}|5\.1|7\.1|ac3|dts)"), " ");
    if (std::regex_search(n, m, re(R"((?:^|[^A-Za-z0-9])(\d{1,3})(?![0-9]))"))) return std::stoi(m[1].str());
    return -1;
}

int season(const std::string &name) {
    std::smatch m;
    if (std::regex_search(name, m, re(R"((\d+))"))) return std::stoi(m[1].str());
    return -1;
}

std::string tags(const std::string &name) {
    std::vector<std::string> out;
    std::smatch m;
    if (std::regex_search(name, m, re(R"(\b(2160p|1080p|720p|480p|4K|UHD)\b)"))) out.push_back(m[1].str());
    if (std::regex_search(name, m, re(R"(\b(x265|H\.?265|HEVC)\b)"))) out.push_back("HEVC");
    else if (std::regex_search(name, m, re(R"(\b(x264|H\.?264|AVC)\b)"))) out.push_back("H.264");
    if (std::regex_search(name, m, re(R"(\b(DTS(-HD)?|TrueHD|EAC3|DD\+|AC3|DD5\.?1|AAC|FLAC)\b)")))
        out.push_back(m[1].str());
    if (std::regex_search(name, m, re(R"(\b(HDR10\+?|HDR|DV)\b)"))) out.push_back(m[1].str());
    std::string s;
    for (auto &x : out) s += (s.empty() ? "" : "  \xC2\xB7  ") + x;
    return s;
}

std::string size_text(int64_t b) {
    char buf[32];
    if (b >= (int64_t)1 << 30) snprintf(buf, sizeof buf, "%.1f GB", b / 1073741824.0);
    else snprintf(buf, sizeof buf, "%.0f MB", b / 1048576.0);
    std::string s = buf;
    for (char &c : s)
        if (c == '.') c = ',';
    return s;
}

std::string duration_text(double sec) {
    int m = (int)(sec / 60 + 0.5);
    char buf[32];
    if (m >= 60) snprintf(buf, sizeof buf, "%d Std. %d Min.", m / 60, m % 60);
    else snprintf(buf, sizeof buf, "%d Min.", m);
    return buf;
}

std::string clock_text(double sec) {
    if (sec < 0) sec = 0;
    int s = (int)sec;
    char buf[32];
    if (s >= 3600) snprintf(buf, sizeof buf, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
    return buf;
}

}  // namespace titles
