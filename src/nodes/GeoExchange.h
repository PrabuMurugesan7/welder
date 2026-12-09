// 3D scenes to and from other apps, through the artist's Blender (the one BlenderRender uses).
//
//   WriteGeo  exports the scene on its scn input (geometry with UVs, normals and textures,
//             cameras, lights, axes as empties), animated over the frames rendered, as Alembic,
//             USD, FBX or a .blend. It renders like a Write: each frame is gathered in execute(),
//             and Blender writes the file once the last frame is in (finishExecute).
//   ReadGeo   (Geo.cpp) reads .obj itself; .abc / .usd* / .fbx / .glb / .gltf go through Blender
//             once (blender/strata_geo_import.py), into a cache of per-frame meshes; its
//             "Cameras and lights" button makes Camera and Light nodes from the file.
//
// Lights: Welder's intensity is what a white diffuse surface facing the light renders to (over
// the distance squared, for point, spot and area lights). In Blender a white diffuse surface
// facing a sun of strength S renders to S / pi, one at distance d from a point or spot light of
// P watts to P / (4 pi^2 d^2), and one facing a small area light to P / (pi^2 d^2), so:
//   sun strength = pi x intensity, point / spot watts = 4 pi^2 x intensity, area watts = pi^2 x intensity.
#pragma once

#include <map>
#include <memory>
#include <string>

#include "../core/Node.h"
#include "Geo.h"

namespace strata::geoexchange {

// Blender's energy for a Welder light of intensity 1 (see above).
double blenderUnits(geo::Light::Type t);

// For a Blender job (blender/strata_bridge.py):
json matrixJson(const geo::M4& m);
geo::M4 cameraMatrix(const cam3d::Camera& c);
// a camera key: matrix (Blender's world), focal, haperture, vaperture, near
json cameraKey(const cam3d::Camera& c);
// a light's fixed settings (type, cone, penumbra, radius, angle, size, disk, shadows) and one key (matrix, color, energy)
json lightProps(const geo::Light& l);
json lightKey(const geo::LightItem& l);
// A mesh as the bridge reads it (count, positions, UVs, normals per corner), in `dir`, named by
// its contents (written once). Returns its path.
std::string writeMesh(const geo::Mesh& m, const std::string& dir);
// Reads one (normals computed per face when the file has none). Null if it can't be read.
std::shared_ptr<geo::Mesh> readMesh(const std::string& path, std::string* err);

// ---- reading .abc / .usd / .fbx / .gltf through Blender
struct Imported {
    std::string dir;                        // the cache folder holding the meshes
    double fps = 0;
    int first = 1, last = 1;
    std::map<int, std::string> frames;      // frame -> mesh file ("": nothing), from that frame on
    int triangles = 0, objects = 0;
    json cameras = json::array(), lights = json::array();
    bool animated() const { return frames.size() > 1; }
};
// Cache one native import frame. Importers call this in increasing frame order.
bool cacheNativeFrame(Imported& result, const geo::Mesh& mesh, int frame, int objects);
// The file read through Blender, from the cache when it has it (keyed by the file's path, size and
// time). Runs Blender (waiting for it) the first time. Null with *err when it can't.
std::shared_ptr<const Imported> import(const std::string& path, std::string* err);
// Forget the cached reading of `path` (ReadGeo's Reload).
void forget(const std::string& path);
// The mesh at `frame` (held at the first / last frame outside the file's range).
std::shared_ptr<const geo::Mesh> meshAt(const Imported& im, double frame, std::string* err);
// Whether ReadGeo reads this file through Blender (by extension).
bool viaBlender(const std::string& path);
// The script Blender runs (exposed for tests).
const char* importScript();

// Camera / Light node params for the cameras and lights in an imported file, keyed per frame
// (constants when they don't change). `index` is one of Imported::cameras / lights.
json cameraNodeParams(const json& camera);
json lightNodeParams(const json& light);

// WriteGeo's last export: "wrote x.abc: 3 meshes, 1 camera, 2 lights, frames 1-24", or the error.
std::string status(Node* writeGeo);

void registerNodes();

}  // namespace strata::geoexchange
