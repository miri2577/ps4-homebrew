// Kleiner JSON-Leser/-Schreiber (für TMDB-Antworten und den Bibliotheks-Cache).
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace json {

struct Value {
    enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;

    const Value &operator[](const char *key) const;
    const Value &operator[](size_t i) const;
    bool is_null() const { return type == NUL; }
    std::string str(const std::string &def = "") const { return type == STR ? s : def; }
    double num(double def = 0) const { return type == NUM ? n : def; }
    long long integer(long long def = 0) const { return type == NUM ? (long long)n : def; }
    bool boolean(bool def = false) const { return type == BOOL ? b : def; }
    size_t size() const { return type == ARR ? arr.size() : type == OBJ ? obj.size() : 0; }

    // Aufbau
    static Value object();
    static Value array();
    static Value string(const std::string &v);
    static Value number(double v);
    static Value boolean_(bool v);
    Value &set(const std::string &key, Value v);
    Value &push(Value v);
};

bool parse(const std::string &text, Value &out);
std::string write(const Value &v);
std::string escape(const std::string &s);

}  // namespace json
