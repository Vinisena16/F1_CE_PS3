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
    std::string missing;    // the file name of a colour picture that was not found
    float kd[3] = {1, 1, 1}, ks = 0.5f, d = 1;   // (kd: linear)
    bool upright = false;   // the UVs were made on an upright picture, not on the game's upside-down .dds copy (sg.py ref_upright)
    bool alpha = false;     // see-through where its picture is: a map_d, or d under 1
};
// kept until the OBJ, a .mtl or a picture of it changes (as seen(): up to a second later)
const std::vector<MtlMat>& mtl_materials(const std::string& obj_path);
// the files the materials came from (the .mtl, its pictures, those not there yet)
const std::vector<std::string>& mtl_files(const std::string& obj_path);
// a material name without Blender's .001 (as Build takes it)
std::string plain_name(const std::string& name);
}  // namespace cm
