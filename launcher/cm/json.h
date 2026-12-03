// JSON for the Content Manager: the pack files season_pack.py writes (entities.json, dynamics.json, template.json)
// and the backend's replies. Objects keep their key order, numbers keep int / float apart (a field is edited as the
// type it has), and dump() writes what Python's json.dumps(v, indent=1) writes, so a Save changes only what was edited.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cm {
struct Json {
    enum Type { NUL, BOOL, INT, FLOAT, STR, ARR, OBJ };
    Type type = NUL;
    bool b = false;
    int64_t i = 0;
    double f = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    Json() = default;
    static Json boolean(bool v) { Json j; j.type = BOOL; j.b = v; return j; }
    static Json integer(int64_t v) { Json j; j.type = INT; j.i = v; return j; }
    static Json number(double v) { Json j; j.type = FLOAT; j.f = v; return j; }
    static Json string(std::string v) { Json j; j.type = STR; j.s = std::move(v); return j; }
    static Json array() { Json j; j.type = ARR; return j; }
    static Json object() { Json j; j.type = OBJ; return j; }

    bool is_null() const { return type == NUL; }
    bool is_num() const { return type == INT || type == FLOAT; }
    double num() const { return type == INT ? (double)i : type == FLOAT ? f : 0; }
    // members (objects): nullptr when missing
    const Json* get(const std::string& k) const;
    Json* get(const std::string& k);
    Json& operator[](const std::string& k);   // adds a null member when missing
    bool has(const std::string& k) const { return get(k) != nullptr; }
    void erase(const std::string& k);
    std::string str(const std::string& k, const std::string& def = {}) const;   // a string member, else def
    // the value as text (numbers, strings, booleans), "" for null / containers
    std::string text() const;
};

// parse: false (and err) on malformed text
bool parse(const std::string& text, Json& out, std::string* err = nullptr);
// json.dumps(v, indent=indent (-1: one line, ", " / ": "), ensure_ascii=ascii)
std::string dump(const Json& v, int indent = 1, bool ascii = false);
// Python's repr() of a float (shortest round trip, "1e-05", "5.0")
std::string float_repr(double v);
bool read_file(const std::string& path, std::string& out);
bool write_file(const std::string& path, const std::string& data);   // via a temporary file, then renamed
}  // namespace cm
