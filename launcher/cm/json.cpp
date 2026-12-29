#include "json.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "fs.h"

namespace cm {
const Json* Json::get(const std::string& k) const {
    for (const auto& [name, v] : o)
        if (name == k) return &v;
    return nullptr;
}
Json* Json::get(const std::string& k) {
    for (auto& [name, v] : o)
        if (name == k) return &v;
    return nullptr;
}
Json& Json::operator[](const std::string& k) {
    if (type != OBJ) *this = object();
    if (Json* v = get(k)) return *v;
    o.emplace_back(k, Json());
    return o.back().second;
}
void Json::erase(const std::string& k) {
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it->first == k) {
            o.erase(it);
            return;
        }
}
std::string Json::str(const std::string& k, const std::string& def) const {
    const Json* v = get(k);
    return v && v->type == STR ? v->s : def;
}
std::string Json::text() const {
    switch (type) {
        case BOOL: return b ? "True" : "False";
        case INT: return std::to_string(i);
        case FLOAT: return float_repr(f);
        case STR: return s;
        default: return {};
    }
}

// ---------------------------------------------------------------- reading
namespace {
struct Reader {
    const std::string& t;
    size_t p = 0;
    std::string err;
    void ws() { while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\r' || t[p] == '\n')) p++; }
    bool fail(const char* what) {
        if (err.empty()) err = std::string(what) + " at byte " + std::to_string(p);
        return false;
    }
    static void utf8(std::string& out, uint32_t u) {
        if (u < 0x80) out += (char)u;
        else if (u < 0x800) { out += (char)(0xC0 | u >> 6); out += (char)(0x80 | (u & 0x3F)); }
        else if (u < 0x10000) { out += (char)(0xE0 | u >> 12); out += (char)(0x80 | (u >> 6 & 0x3F)); out += (char)(0x80 | (u & 0x3F)); }
        else {
            out += (char)(0xF0 | u >> 18); out += (char)(0x80 | (u >> 12 & 0x3F));
            out += (char)(0x80 | (u >> 6 & 0x3F)); out += (char)(0x80 | (u & 0x3F));
        }
    }
    bool hex4(uint32_t& u) {
        if (p + 4 > t.size()) return fail("short \\u escape");
        u = 0;
        for (int k = 0; k < 4; k++) {
            const char c = t[p++];
            u <<= 4;
            if (c >= '0' && c <= '9') u |= c - '0';
            else if (c >= 'a' && c <= 'f') u |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') u |= c - 'A' + 10;
            else return fail("bad \\u escape");
        }
        return true;
    }
    bool string(std::string& out) {
        p++;   // "
        while (p < t.size() && t[p] != '"') {
            const char c = t[p++];
            if (c != '\\') { out += c; continue; }
            if (p >= t.size()) break;
            const char e = t[p++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    uint32_t u;
                    if (!hex4(u)) return false;
                    if (u >= 0xD800 && u < 0xDC00 && p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u') {
                        p += 2;
                        uint32_t lo;
                        if (!hex4(lo)) return false;
                        u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(out, u);
                    break;
                }
                default: out += e;
            }
        }
        if (p >= t.size()) return fail("unterminated string");
        p++;
        return true;
    }
    bool value(Json& v, int depth) {
        if (depth > 200) return fail("too deep");
        ws();
        if (p >= t.size()) return fail("unexpected end");
        const char c = t[p];
        if (c == '{') {
            v = Json::object();
            p++;
            ws();
            if (p < t.size() && t[p] == '}') { p++; return true; }
            for (;;) {
                ws();
                if (p >= t.size() || t[p] != '"') return fail("expected a key");
                std::string k;
                if (!string(k)) return false;
                ws();
                if (p >= t.size() || t[p] != ':') return fail("expected ':'");
                p++;
                v.o.emplace_back(std::move(k), Json());
                if (!value(v.o.back().second, depth + 1)) return false;
                ws();
                if (p < t.size() && t[p] == ',') { p++; continue; }
                if (p < t.size() && t[p] == '}') { p++; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            v = Json::array();
            p++;
            ws();
            if (p < t.size() && t[p] == ']') { p++; return true; }
            for (;;) {
                v.a.emplace_back();
                if (!value(v.a.back(), depth + 1)) return false;
                ws();
                if (p < t.size() && t[p] == ',') { p++; continue; }
                if (p < t.size() && t[p] == ']') { p++; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            v = Json::string({});
            return string(v.s);
        }
        auto word = [&](const char* w) {
            const size_t n = strlen(w);
            if (t.compare(p, n, w) != 0) return false;
            p += n;
            return true;
        };
        if (word("true")) { v = Json::boolean(true); return true; }
        if (word("false")) { v = Json::boolean(false); return true; }
        if (word("null")) { v = Json(); return true; }
        if (word("NaN")) { v = Json::number(NAN); return true; }
        if (word("Infinity")) { v = Json::number(INFINITY); return true; }
        if (word("-Infinity")) { v = Json::number(-INFINITY); return true; }
        const size_t start = p;
        bool fl = false;
        if (p < t.size() && t[p] == '-') p++;
        while (p < t.size() && (isdigit((unsigned char)t[p]) || t[p] == '.' || t[p] == 'e' || t[p] == 'E' || t[p] == '+' || t[p] == '-')) {
            if (t[p] == '.' || t[p] == 'e' || t[p] == 'E') fl = true;
            p++;
        }
        if (p == start) return fail("unexpected character");
        const char* b = t.data() + start;
        const char* e = t.data() + p;
        if (!fl) {
            int64_t iv = 0;
            if (std::from_chars(b, e, iv).ec == std::errc()) { v = Json::integer(iv); return true; }
        }
        double d = 0;
        if (std::from_chars(b, e, d).ec != std::errc()) return fail("bad number");
        v = Json::number(d);
        return true;
    }
};

void escape(std::string& out, const std::string& s, bool ascii) {
    out += '"';
    for (size_t k = 0; k < s.size(); k++) {
        const unsigned char c = (unsigned char)s[k];
        switch (c) {
            case '"': out += "\\\""; continue;
            case '\\': out += "\\\\"; continue;
            case '\n': out += "\\n"; continue;
            case '\r': out += "\\r"; continue;
            case '\t': out += "\\t"; continue;
            case '\b': out += "\\b"; continue;
            case '\f': out += "\\f"; continue;
        }
        char buf[16];
        if (c < 0x20) {
            snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else if (c < 0x80 || !ascii) {
            out += (char)c;
        } else {   // a UTF-8 sequence -> \uXXXX (a surrogate pair above U+FFFF), as Python's ensure_ascii
            uint32_t u = 0;
            int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            u = c & (0x3F >> n);
            for (int m = 0; m < n && k + 1 < s.size(); m++) u = u << 6 | ((unsigned char)s[++k] & 0x3F);
            if (u >= 0x10000) {
                u -= 0x10000;
                snprintf(buf, sizeof(buf), "\\u%04x\\u%04x", 0xD800 + (u >> 10), 0xDC00 + (u & 0x3FF));
            } else {
                snprintf(buf, sizeof(buf), "\\u%04x", u);
            }
            out += buf;
        }
    }
    out += '"';
}

void write(std::string& out, const Json& v, int indent, bool ascii, int level) {
    auto newline = [&](int lv) {
        if (indent < 0) return;
        out += '\n';
        out.append((size_t)(indent * lv), ' ');
    };
    const char* sep = indent < 0 ? ", " : ",";
    switch (v.type) {
        case Json::NUL: out += "null"; return;
        case Json::BOOL: out += v.b ? "true" : "false"; return;
        case Json::INT: out += std::to_string(v.i); return;
        case Json::FLOAT:
            if (std::isnan(v.f)) out += "NaN";
            else if (std::isinf(v.f)) out += v.f > 0 ? "Infinity" : "-Infinity";
            else out += float_repr(v.f);
            return;
        case Json::STR: escape(out, v.s, ascii); return;
        case Json::ARR:
            if (v.a.empty()) { out += "[]"; return; }
            out += '[';
            for (size_t k = 0; k < v.a.size(); k++) {
                if (k) out += sep;
                newline(level + 1);
                write(out, v.a[k], indent, ascii, level + 1);
            }
            newline(level);
            out += ']';
            return;
        case Json::OBJ:
            if (v.o.empty()) { out += "{}"; return; }
            out += '{';
            for (size_t k = 0; k < v.o.size(); k++) {
                if (k) out += sep;
                newline(level + 1);
                escape(out, v.o[k].first, ascii);
                out += ": ";
                write(out, v.o[k].second, indent, ascii, level + 1);
            }
            newline(level);
            out += '}';
            return;
    }
}
}  // namespace

bool parse(const std::string& text, Json& out, std::string* err) {
    Reader r{text};
    if (!r.value(out, 0)) {
        if (err) *err = r.err;
        return false;
    }
    r.ws();
    if (r.p != text.size()) {
        if (err) *err = "extra data at byte " + std::to_string(r.p);
        return false;
    }
    return true;
}

std::string dump(const Json& v, int indent, bool ascii) {
    std::string out;
    write(out, v, indent, ascii, 0);
    return out;
}

std::string float_repr(double v) {
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::scientific);
    std::string sci(buf, r.ptr);   // [-]d[.ddd]e[+-]XX, the shortest digits that read back as v
    const bool neg = sci[0] == '-';
    if (neg) sci.erase(0, 1);
    const size_t e = sci.find('e');
    std::string digits = sci.substr(0, e);
    const int exp10 = atoi(sci.c_str() + e + 1);
    digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
    const int decpt = exp10 + 1;   // value = 0.digits * 10^decpt
    std::string out = neg ? "-" : "";
    if (decpt <= -4 || decpt > 16) {   // Python's repr: exponent form
        out += digits[0];
        if (digits.size() > 1) out += "." + digits.substr(1);
        char eb[16];
        snprintf(eb, sizeof(eb), "e%c%02d", exp10 < 0 ? '-' : '+', std::abs(exp10));
        return out + eb;
    }
    if (decpt <= 0) return out + "0." + std::string((size_t)-decpt, '0') + digits;
    if ((size_t)decpt >= digits.size()) return out + digits + std::string((size_t)decpt - digits.size(), '0') + ".0";
    return out + digits.substr(0, (size_t)decpt) + "." + digits.substr((size_t)decpt);
}

bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(P(path), std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool write_file(const std::string& path, const std::string& data) {
    std::error_code ec;
    const std::filesystem::path p = P(path), tmp = P(path + ".tmp");
    std::filesystem::create_directories(p.parent_path(), ec);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    std::filesystem::rename(tmp, p, ec);
    unsee(path);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}
}  // namespace cm
