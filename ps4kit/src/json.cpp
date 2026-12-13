#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace json {

namespace {

const Value &null_value() {
    static const Value v;
    return v;
}

struct Parser {
    const char *p, *e;
    int depth = 0;

    void ws() {
        while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
    }

    static void utf8(std::string &out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool hex4(unsigned &v) {
        if (e - p < 4) return false;
        v = 0;
        for (int i = 0; i < 4; i++) {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool string(std::string &out) {
        if (p >= e || *p != '"') return false;
        p++;
        while (p < e && *p != '"') {
            char c = *p++;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (p >= e) return false;
            char x = *p++;
            switch (x) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    p += 2;
                    unsigned lo;
                    if (!hex4(lo)) return false;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(out, cp);
                break;
            }
            default: return false;
            }
        }
        if (p >= e) return false;
        p++;
        return true;
    }

    bool value(Value &v) {
        if (++depth > 64) return false;
        ws();
        if (p >= e) return false;
        bool ok = true;
        if (*p == '{') {
            v.type = Value::OBJ;
            p++;
            ws();
            if (p < e && *p == '}') p++;
            else {
                for (;;) {
                    ws();
                    std::string key;
                    if (!string(key)) { ok = false; break; }
                    ws();
                    if (p >= e || *p != ':') { ok = false; break; }
                    p++;
                    Value child;
                    if (!value(child)) { ok = false; break; }
                    v.obj.emplace_back(std::move(key), std::move(child));
                    ws();
                    if (p < e && *p == ',') { p++; continue; }
                    if (p < e && *p == '}') { p++; break; }
                    ok = false;
                    break;
                }
            }
        } else if (*p == '[') {
            v.type = Value::ARR;
            p++;
            ws();
            if (p < e && *p == ']') p++;
            else {
                for (;;) {
                    Value child;
                    if (!value(child)) { ok = false; break; }
                    v.arr.push_back(std::move(child));
                    ws();
                    if (p < e && *p == ',') { p++; continue; }
                    if (p < e && *p == ']') { p++; break; }
                    ok = false;
                    break;
                }
            }
        } else if (*p == '"') {
            v.type = Value::STR;
            ok = string(v.s);
        } else if (e - p >= 4 && !strncmp(p, "true", 4)) {
            v.type = Value::BOOL;
            v.b = true;
            p += 4;
        } else if (e - p >= 5 && !strncmp(p, "false", 5)) {
            v.type = Value::BOOL;
            p += 5;
        } else if (e - p >= 4 && !strncmp(p, "null", 4)) {
            p += 4;
        } else {
            char buf[64];
            size_t n = 0;
            while (p < e && n < sizeof buf - 1 && (strchr("+-0123456789.eE", *p))) buf[n++] = *p++;
            buf[n] = 0;
            if (!n) return false;
            v.type = Value::NUM;
            v.n = strtod(buf, nullptr);
        }
        depth--;
        return ok;
    }
};

void write_to(const Value &v, std::string &o) {
    switch (v.type) {
    case Value::NUL: o += "null"; break;
    case Value::BOOL: o += v.b ? "true" : "false"; break;
    case Value::NUM: {
        char buf[32];
        if (std::fabs(v.n - std::round(v.n)) < 1e-9 && std::fabs(v.n) < 1e15) snprintf(buf, sizeof buf, "%lld", (long long)v.n);
        else snprintf(buf, sizeof buf, "%.6g", v.n);
        o += buf;
        break;
    }
    case Value::STR: o += '"'; o += escape(v.s); o += '"'; break;
    case Value::ARR:
        o += '[';
        for (size_t i = 0; i < v.arr.size(); i++) {
            if (i) o += ',';
            write_to(v.arr[i], o);
        }
        o += ']';
        break;
    case Value::OBJ:
        o += '{';
        for (size_t i = 0; i < v.obj.size(); i++) {
            if (i) o += ',';
            o += '"';
            o += escape(v.obj[i].first);
            o += "\":";
            write_to(v.obj[i].second, o);
        }
        o += '}';
        break;
    }
}

}  // namespace

const Value &Value::operator[](const char *key) const {
    if (type != OBJ) return null_value();
    for (auto &kv : obj)
        if (kv.first == key) return kv.second;
    return null_value();
}

const Value &Value::operator[](size_t i) const {
    if (type != ARR || i >= arr.size()) return null_value();
    return arr[i];
}

Value Value::object() { Value v; v.type = OBJ; return v; }
Value Value::array() { Value v; v.type = ARR; return v; }
Value Value::string(const std::string &s) { Value v; v.type = STR; v.s = s; return v; }
Value Value::number(double n) { Value v; v.type = NUM; v.n = n; return v; }
Value Value::boolean_(bool b) { Value v; v.type = BOOL; v.b = b; return v; }

Value &Value::set(const std::string &key, Value v) {
    type = OBJ;
    for (auto &kv : obj)
        if (kv.first == key) { kv.second = std::move(v); return *this; }
    obj.emplace_back(key, std::move(v));
    return *this;
}

Value &Value::push(Value v) {
    type = ARR;
    arr.push_back(std::move(v));
    return *this;
}

bool parse(const std::string &text, Value &out) {
    Parser ps{text.data(), text.data() + text.size()};
    out = Value{};
    if (!ps.value(out)) return false;
    ps.ws();
    return ps.p == ps.e;
}

std::string write(const Value &v) {
    std::string o;
    write_to(v, o);
    return o;
}

std::string escape(const std::string &s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\u%04x", c);
                o += buf;
            } else o += (char)c;
        }
    }
    return o;
}

}  // namespace json
