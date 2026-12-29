#include "mtl.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

#include "fs.h"
#include "json.h"

namespace cm {
namespace {
std::string trim_s(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

bool image_file(const std::string& p) {   // a PNG or BMP (by its signature)
    if (p.empty() || is_dir(p) || !exists(p)) return false;
    std::ifstream f(P(p), std::ios::binary);
    unsigned char h[8] = {};
    f.read((char*)h, 8);
    const size_t n = (size_t)f.gcount();
    return (n >= 8 && h[0] == 0x89 && h[1] == 'P' && h[2] == 'N' && h[3] == 'G') || (n >= 2 && h[0] == 'B' && h[1] == 'M');
}

// tools/sg.py mtl_image: the rest of a map line (options, then the path, which may hold spaces)
std::string mtl_image(const std::string& mtl_dir, const std::string& rest) {
    std::vector<std::string> toks;
    std::istringstream is(rest);
    for (std::string t; is >> t;) toks.push_back(t);
    if (toks.empty()) return "";
    std::vector<std::string> cands = {trim_s(rest)};
    for (size_t i = 1; i < toks.size(); i++) {
        std::string c;
        for (size_t k = i; k < toks.size(); k++) c += (c.empty() ? "" : " ") + toks[k];
        cands.push_back(c);
    }
    auto norm = [](std::string s) {
        for (char& ch : s)
            if (ch == '\\') ch = '/';
        if (s.size() > 1 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
        return s;
    };
    std::vector<std::string> given;
    for (const std::string& c : cands) {
        const std::string n = norm(c);
        given.push_back(U(P(mtl_dir) / P(n)));   // an absolute path stays as it is
    }
    const std::string name = file_name(norm(cands.back())), st = stem(name);
    std::vector<std::string> folders = {mtl_dir, join(parent(mtl_dir), "livery")};
    for (const std::string& g : given)
        if (is_dir(parent(g))) folders.push_back(parent(g));
    for (const std::string& d : folders)
        if (image_file(join(d, st + ".png"))) return join(d, st + ".png");
    for (const std::string& g : given)
        if (image_file(g)) return g;
    for (const std::string& d : folders)
        if (image_file(join(d, name))) return join(d, name);
    return "";
}

// tools/sg.py specular_file
std::string specular_file(const std::string& base, const std::string& mtl_dir) {
    const std::string st = stem(base);
    for (const std::string& d : {parent(base), mtl_dir, join(parent(mtl_dir), "livery")})
        for (const char* sfx : {"_s", "_spec", "_specular"})
            if (exists(join(d, st + sfx + ".png"))) return join(d, st + sfx + ".png");
    return "";
}

struct Cached {
    std::vector<int64_t> stamps;
    std::vector<std::string> files;
    std::vector<MtlMat> mats;
};
std::map<std::string, Cached> g_cache;

std::vector<std::string> mtllibs(const std::string& obj) {
    std::vector<std::string> libs;
    std::ifstream f(P(obj), std::ios::binary);
    for (std::string line; std::getline(f, line);) {
        if (line.rfind("mtllib ", 0) == 0) libs.push_back(join(parent(obj), trim_s(line.substr(7))));
        else if (line.rfind("v ", 0) == 0) break;   // (mtllib comes first)
    }
    return libs;
}
}  // namespace

std::string plain_name(const std::string& n) {
    const size_t k = n.size();
    const bool numbered = k > 4 && n[k - 4] == '.' && isdigit((unsigned char)n[k - 3]) && isdigit((unsigned char)n[k - 2]) && isdigit((unsigned char)n[k - 1]);
    return numbered ? n.substr(0, k - 4) : n;
}

const std::vector<std::string>& mtl_files(const std::string& obj_path) {
    mtl_materials(obj_path);
    return g_cache[obj_path].files;
}

const std::vector<MtlMat>& mtl_materials(const std::string& obj_path) {
    Cached& c = g_cache[obj_path];
    bool fresh = !c.files.empty();
    for (size_t i = 0; fresh && i < c.files.size(); i++) fresh = seen(c.files[i]) == c.stamps[i];
    if (fresh) return c.mats;
    c = Cached{};
    c.files.push_back(obj_path);
    std::vector<std::string> awaited;   // where a picture that was not found is looked for first
    for (const std::string& lib : mtllibs(obj_path)) {
        c.files.push_back(lib);
        std::string text;
        if (!read_file(lib, text)) continue;
        const std::string dir = parent(lib);
        MtlMat* cur = nullptr;
        std::string ks_map;
        auto finish = [&] {
            if (!cur) return;
            if (!ks_map.empty()) cur->spec = mtl_image(dir, ks_map);
            if (cur->spec.empty() && !cur->base.empty()) cur->spec = specular_file(cur->base, dir);
            if (cur->spec.empty() && !cur->base.empty() && lower(cur->base).size() > 4 &&
                lower(cur->base).substr(cur->base.size() - 4) == ".png")
                cur->spec_new = join(parent(cur->base), stem(cur->base) + "_s.png");
            ks_map.clear();
        };
        std::istringstream is(text);
        for (std::string line; std::getline(is, line);) {
            line = trim_s(line);
            const size_t sp = line.find_first_of(" \t");
            const std::string key = line.substr(0, sp), rest = sp == std::string::npos ? "" : trim_s(line.substr(sp));
            if (key == "newmtl") {
                finish();
                c.mats.push_back(MtlMat{});
                cur = &c.mats.back();
                cur->name = plain_name(rest);
            } else if (!cur) {
                continue;
            } else if (key == "Kd") {
                sscanf(rest.c_str(), "%f %f %f", &cur->kd[0], &cur->kd[1], &cur->kd[2]);
            } else if (key == "Ks") {
                float k[3] = {0.5f, 0.5f, 0.5f};
                sscanf(rest.c_str(), "%f %f %f", &k[0], &k[1], &k[2]);
                cur->ks = (k[0] + k[1] + k[2]) / 3;
            } else if (key == "d") {
                cur->d = (float)atof(rest.c_str());
                cur->alpha |= cur->d < 1;
            } else if (key == "map_d") {
                cur->alpha = true;
            } else if (key == "map_Kd") {
                cur->base = mtl_image(dir, rest);
                cur->upright = !cur->base.empty() && (rest.size() < 4 || lower(rest).compare(rest.size() - 4, 4, ".dds") != 0);
                if (cur->base.empty() && !rest.empty()) {
                    cur->missing = file_name(rest);
                    for (const std::string& d : {dir, join(parent(dir), "livery")}) awaited.push_back(join(d, stem(rest) + ".png"));
                }
            } else if (key == "map_Ks") {
                ks_map = rest;
            }
        }
        finish();
    }
    for (const MtlMat& m : c.mats)
        for (const std::string& f : {m.base, m.spec, m.spec_new})
            if (!f.empty()) c.files.push_back(f);
    c.files.insert(c.files.end(), awaited.begin(), awaited.end());
    for (const std::string& f : c.files) unsee(f), c.stamps.push_back(seen(f));
    return c.mats;
}
}  // namespace cm
