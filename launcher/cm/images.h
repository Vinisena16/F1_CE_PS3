// Pictures for the Content Manager: PNGs decoded on a worker thread (SDL's PNG loader), made into textures on the
// main thread a few per frame, reloaded when the file changes on disk. Thumbnails are box-filtered down to at most
// 512 pixels; the full picture is loaded for the viewer and the preview editor.
#pragma once
#include <memory>
#include <string>
#include <vector>

struct SDL_Renderer;
struct SDL_Texture;

namespace cm {
struct Pixels {   // RGBA, rows top first
    int w = 0, h = 0;
    std::vector<unsigned char> px;
};

namespace images {
enum State { NONE, LOADING, READY, FAILED };
struct Image {
    State state = NONE;
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;            // the file's size (the texture may be smaller)
    std::string error;
};
void init(SDL_Renderer* r, unsigned wake_event);
// the picture (loading it when needed); full: the texture at the file's size
const Image& get(const std::string& path, bool full = false);
// the decoded pixels, read now (cached until the file changes); nullptr when it cannot be read
std::shared_ptr<const Pixels> pixels(const std::string& path, std::string* err = nullptr);
// the same, not kept (any thread); nullptr when it cannot be read
std::shared_ptr<const Pixels> read(const std::string& path);
// a texture made from pixels (the caller destroys it)
SDL_Texture* texture(const Pixels& p);
void forget(const std::string& path);   // reload on the next get (a file just written)
void frame();                           // main thread: textures for what was decoded, file change checks
void shutdown();
bool busy();                            // still decoding
}  // namespace images
}  // namespace cm
