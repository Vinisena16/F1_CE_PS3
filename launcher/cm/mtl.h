// The materials of a model file's .mtl (an OBJ's mtllib), with their pictures found the way season_pack.py build
// finds them (tools/sg.py mtl_image / specular_file), so the Content Manager shows the pictures Build uses:
//   colour    map_Kd: a PNG of that name next to the .mtl or in the team's livery/ folder first, then the path the
//             .mtl names (a PNG or BMP; a model made elsewhere names its textures by paths on its author's PC)
//   specular  map_Ks, else <colour picture>_s.png (or _spec, _specular) next to the colour picture, next to the .mtl
//             or in livery/; Build makes a flat <colour picture>_s.png to paint when there is none (spec_new)
#pragma once
#include <string>
#include <vector>

namespace cm {
struct MtlMat {
    std::string name;
    std::string base;       // the colour picture ("" when the material has none or it was not found)
    std::string spec;       // the specular map ("" when there is none)
    std::string spec_new;   // where Build makes the flat specular map (no spec yet, a PNG colour picture)
    float kd[3] = {1, 1, 1}, ks = 0.5f, d = 1;
};
std::vector<MtlMat> mtl_materials(const std::string& obj_path);   // cached until the OBJ or a .mtl changes
}  // namespace cm
