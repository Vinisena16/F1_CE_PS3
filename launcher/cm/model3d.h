// The CPU 3D models of the Content Manager (model3d.cpp): glTF geometry and textures, and the z-buffered rasterizer
// the 3D viewer draws with; the helmet livery editor (livery.cpp) draws its helmet with them too.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "images.h"

struct SDL_Texture;

namespace cm {
namespace m3d {
struct Level { int w, h; std::vector<uint32_t> px; };   // RGBA (R in the low byte)
struct Tex {
    std::vector<Level> levels;
    uint8_t low = 255;   // the lowest alpha in the picture
};
struct Mat {
    std::string name;
    std::shared_ptr<Tex> base, decal;
    uint32_t colour = 0xffb4b4b4;
    bool blend = false, hidden = false;
    bool turned = false;  // an OBJ's faces of it have the game's UVs, for its upside-down pictures
    bool known = false;   // its file (or its name) says how it looks
    uint8_t fade = 0;   // not 0: drawn see-through with this alpha (the car around the driver)
};
struct Vtx { float p[3], n[3], uv0[2], uv1[2]; };
struct Prim { int mat; std::vector<uint32_t> idx; bool hidden = false; };
struct Object { std::string path; size_t v0, v1, p0, p1; };   // a part (node path, lower case): its vertices and prims
struct Model {
    std::vector<Vtx> v;
    std::vector<Prim> prims;
    std::vector<Object> objects;
    std::vector<Mat> mats;
    float mn[3] = {1e9f, 1e9f, 1e9f}, mx[3] = {-1e9f, -1e9f, -1e9f};
    size_t tris = 0;
};
// a texture with its box-filtered mip chain
std::shared_ptr<Tex> make_tex(const Pixels& p);
std::shared_ptr<Tex> make_tex(int w, int h, const uint32_t* px);

// how a model's materials and parts are chosen: texture paths replacing the file's, parts left out
struct Rules {
    std::function<std::string(const std::string& material, const std::string& image)> base;   // "" = the file's
    std::function<bool(const std::string& node_path)> skip;
};
// one glTF binary file into m (its materials after those m has)
bool load_glb(const std::string& path, const Rules& rules, Model& m, std::string& err);

// the camera: turned around tgt by yaw / pitch at dist; ortho: a parallel view ortho_h world units high
struct Camera {
    float yaw = 0.6f, pitch = 0.25f, dist = 1, tgt[3] = {0, 0, 0};
    bool ortho = false;
    float ortho_h = 1;
};
struct Basis {
    float eye[3], f[3], r[3], u[3];   // position, forward, right, up
    float focal;                      // pixels per unit at distance 1 (perspective) or per unit (ortho)
};
Basis basis(const Camera& c, int H);
// a point to the picture's pixels; false behind the camera
bool project(const Camera& c, const Basis& b, int W, int H, const float p[3], float& x, float& y);
// draws the model into col (RGBA), on every core; uv (2 floats a pixel, -1 where no solid part): the first texture
// coordinates seen at each pixel. From the main thread only
void render(const Model& m, const Camera& c, int W, int H, std::vector<uint32_t>& col, std::vector<float>* uv = nullptr);
// a picture drawn at twice W x H down to W x H (smooth edges)
void halve(const std::vector<uint32_t>& big, int W, int H, std::vector<uint32_t>& out);
// W x H pixels into the top left of a streaming texture
void upload(SDL_Texture* t, const std::vector<uint32_t>& px, int W, int H);
}  // namespace m3d
}  // namespace cm
