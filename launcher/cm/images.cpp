#include "images.h"

#include <SDL3/SDL.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "fs.h"

namespace cm::images {
namespace {
constexpr int THUMB = 512;

struct Entry {
    Image img;
    std::string path;
    bool full = false;
    int64_t mtime = 0;
    Uint64 checked = 0, used = 0;
    bool queued = false;
};
SDL_Renderer* g_r = nullptr;
unsigned g_wake = 0;
std::unordered_map<std::string, Entry> g_entries;   // (main thread)

// decoding: keys in, results out
struct Done { std::string key; int64_t mtime; std::shared_ptr<Pixels> px; int w, h; std::string err; };
std::mutex g_m;
std::condition_variable g_cv;
std::deque<std::pair<std::string, std::pair<std::string, bool>>> g_todo;   // key, (path, full); newest first
std::deque<Done> g_done;
bool g_stop = false;
int g_decoding = 0;
std::thread g_worker;

bool decode(const std::string& path, Pixels& out, std::string& err) {
    // (a BMP: a model's texture made elsewhere, named by its .mtl)
    const bool bmp = lower(path).size() > 4 && lower(path).substr(path.size() - 4) == ".bmp";
    SDL_Surface* s = bmp ? SDL_LoadBMP(path.c_str()) : SDL_LoadPNG(path.c_str());
    if (!s) {
        err = SDL_GetError();
        return false;
    }
    SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!c) {
        err = SDL_GetError();
        return false;
    }
    out.w = c->w;
    out.h = c->h;
    out.px.resize((size_t)c->w * c->h * 4);
    for (int y = 0; y < c->h; y++)
        memcpy(out.px.data() + (size_t)y * c->w * 4, (const unsigned char*)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
    SDL_DestroySurface(c);
    return true;
}

// a normal map as the game stores it (X in the alpha, no red: season_pack.py exports it so) is shown as the usual
// blue one; an ordinary one is left as it is
void show_normal(const std::string& path, Pixels& p) {
    const std::string st = lower(stem(path));
    if (st.size() < 2 || st.compare(st.size() - 2, 2, "_n") != 0) return;
    for (size_t i = 0; i < p.px.size(); i += 4)
        if (p.px[i]) return;
    for (size_t i = 0; i < p.px.size(); i += 4) p.px[i] = p.px[i + 3], p.px[i + 3] = 255;
}

// a 2x2 box filter (gtf.mip_chain's: a 1 pixel wide side uses its one pixel twice)
Pixels half(const Pixels& p) {
    Pixels o;
    o.w = std::max(1, p.w / 2);
    o.h = std::max(1, p.h / 2);
    o.px.resize((size_t)o.w * o.h * 4);
    for (int y = 0; y < o.h; y++) {
        const int y0 = std::min(p.h - 1, 2 * y), y1 = std::min(p.h - 1, 2 * y + 1);
        for (int x = 0; x < o.w; x++) {
            const int x0 = std::min(p.w - 1, 2 * x), x1 = p.w == 1 ? x0 : std::min(p.w - 1, 2 * x + 1);
            for (int k = 0; k < 4; k++) {
                const int s = p.px[((size_t)y0 * p.w + x0) * 4 + k] + p.px[((size_t)y0 * p.w + x1) * 4 + k] +
                              p.px[((size_t)y1 * p.w + x0) * 4 + k] + p.px[((size_t)y1 * p.w + x1) * 4 + k];
                o.px[((size_t)y * o.w + x) * 4 + k] = (unsigned char)((s + 2) >> 2);
            }
        }
    }
    return o;
}

void worker() {
    for (;;) {
        std::string key, path;
        bool full;
        {
            std::unique_lock l(g_m);
            g_cv.wait(l, [] { return g_stop || !g_todo.empty(); });
            if (g_stop) return;
            key = g_todo.front().first;
            path = g_todo.front().second.first;
            full = g_todo.front().second.second;
            g_todo.pop_front();
            g_decoding++;
        }
        Done d{key, mtime(path), std::make_shared<Pixels>(), 0, 0, {}};
        if (decode(path, *d.px, d.err)) {
            show_normal(path, *d.px);
            d.w = d.px->w;
            d.h = d.px->h;
            while (!full && std::max(d.px->w, d.px->h) > THUMB) *d.px = half(*d.px);
        } else {
            d.px.reset();
        }
        {
            std::lock_guard l(g_m);
            g_done.push_back(std::move(d));
            g_decoding--;
        }
        SDL_Event e{};
        e.type = g_wake;
        SDL_PushEvent(&e);
    }
}

void queue(Entry& e, const std::string& key) {
    if (e.queued) return;
    e.queued = true;
    if (e.img.state != READY) e.img.state = LOADING;
    {
        std::lock_guard l(g_m);
        g_todo.push_front({key, {e.path, e.full}});
    }
    g_cv.notify_one();
}

std::mutex g_px_m;
std::map<std::string, std::pair<int64_t, std::shared_ptr<const Pixels>>> g_px;
}  // namespace

void init(SDL_Renderer* r, unsigned wake_event) {
    g_r = r;
    g_wake = wake_event;
    g_worker = std::thread(worker);
}

const Image& get(const std::string& path, bool full) {
    static const Image none;
    if (path.empty()) return none;
    const std::string key = full ? path + "\x01" : path;
    Entry& e = g_entries[key];
    const Uint64 now = SDL_GetTicks();
    e.used = now;
    if (e.path.empty()) {
        e.path = path;
        e.full = full;
        e.mtime = seen(path);
        e.checked = now;
        if (!e.mtime) e.img.state = FAILED, e.img.error = "missing";
        else queue(e, key);
    } else if (!e.queued && now - e.checked > 1000) {   // changed on disk: decoded again (the old one shows meanwhile)
        e.checked = now;
        const int64_t m = seen(path);
        if (m != e.mtime) {
            e.mtime = m;
            if (!m) {
                if (e.img.tex) SDL_DestroyTexture(e.img.tex);
                e.img = {FAILED, nullptr, 0, 0, "missing"};
            } else {
                queue(e, key);
            }
        }
    }
    return e.img;
}

SDL_Texture* texture(const Pixels& p) {
    if (!p.w || !p.h) return nullptr;
    SDL_Texture* t = SDL_CreateTexture(g_r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, p.w, p.h);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, p.px.data(), p.w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

std::shared_ptr<const Pixels> pixels(const std::string& path, std::string* err) {
    const int64_t m = mtime(path);
    {
        std::lock_guard l(g_px_m);
        auto it = g_px.find(path);
        if (it != g_px.end() && it->second.first == m && m) return it->second.second;
    }
    auto p = std::make_shared<Pixels>();
    std::string e;
    if (!m || !decode(path, *p, e)) {
        if (err) *err = m ? e : "missing";
        return nullptr;
    }
    std::lock_guard l(g_px_m);
    if (g_px.size() > 64) g_px.clear();
    g_px[path] = {m, p};
    return p;
}

std::shared_ptr<const Pixels> read(const std::string& path) {
    auto p = std::make_shared<Pixels>();
    std::string e;
    return decode(path, *p, e) ? p : nullptr;
}

void forget(const std::string& path) {
    unsee(path);
    for (const std::string& key : {path, path + "\x01"})
        if (auto it = g_entries.find(key); it != g_entries.end()) it->second.checked = 0;
    std::lock_guard l(g_px_m);
    g_px.erase(path);
}

void frame() {
    std::deque<Done> done;
    {
        std::lock_guard l(g_m);
        // a few per frame: the window stays smooth while a page of pictures comes in
        for (int n = 0; n < 6 && !g_done.empty(); n++) {
            done.push_back(std::move(g_done.front()));
            g_done.pop_front();
        }
    }
    for (Done& d : done) {
        auto it = g_entries.find(d.key);
        if (it == g_entries.end()) continue;
        Entry& e = it->second;
        e.queued = false;
        e.mtime = d.mtime;
        if (!d.px) {
            if (e.img.tex) SDL_DestroyTexture(e.img.tex);
            e.img = {FAILED, nullptr, 0, 0, d.err};
            continue;
        }
        SDL_Texture* t = texture(*d.px);
        if (e.img.tex) SDL_DestroyTexture(e.img.tex);
        e.img = {t ? READY : FAILED, t, d.w, d.h, t ? std::string() : SDL_GetError()};
    }
    if (!done.empty()) {   // more to come: draw again soon
        std::lock_guard l(g_m);
        if (!g_done.empty()) {
            SDL_Event e{};
            e.type = g_wake;
            SDL_PushEvent(&e);
        }
    }
    // textures not drawn for a minute go (they come back when shown again)
    static Uint64 last_sweep = 0;
    const Uint64 now = SDL_GetTicks();
    if (now - last_sweep > 10000 && g_entries.size() > 150) {
        last_sweep = now;
        for (auto it = g_entries.begin(); it != g_entries.end();) {
            if (!it->second.queued && now - it->second.used > 60000) {
                if (it->second.img.tex) SDL_DestroyTexture(it->second.img.tex);
                it = g_entries.erase(it);
            } else {
                ++it;
            }
        }
    }
}

bool busy() {
    std::lock_guard l(g_m);
    return g_decoding > 0 || !g_todo.empty() || !g_done.empty();
}

void shutdown() {
    {
        std::lock_guard l(g_m);
        g_stop = true;
    }
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
    for (auto& [k, e] : g_entries)
        if (e.img.tex) SDL_DestroyTexture(e.img.tex);
    g_entries.clear();
}
}  // namespace cm::images
