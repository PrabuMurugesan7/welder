// WriteGeo and the Blender side of ReadGeo (GeoExchange.h).
#include "GeoExchange.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <list>
#include <mutex>
#include <set>
#include <thread>

#include "../color/Color.h"
#include "../core/CacheDir.h"
#include "../core/Comp.h"
#include "../core/Engine.h"
#include "../core/Platform.h"
#include "../core/Process.h"
#include "../io/ExrIO.h"
#include "BlenderNode.h"
#include "GeoImportScript.h"
#include "SceneImport.h"

namespace strata::geoexchange {

namespace fs = std::filesystem;
using cam3d::M3;
using cam3d::V3;
using geo::Light;
using geo::M4;

namespace {

fs::path u8(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }
std::string str(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
std::string hex(uint64_t h) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
    return b;
}
std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string tail(const fs::path& path, size_t lines = 12) {
    std::ifstream f(path);
    std::vector<std::string> all;
    std::string l;
    while (std::getline(f, l)) all.push_back(l);
    std::string out;
    for (size_t i = all.size() > lines ? all.size() - lines : 0; i < all.size(); ++i) out += all[i] + "\n";
    return out;
}
std::string stamp() { return hex((uint64_t)std::chrono::steady_clock::now().time_since_epoch().count()); }

// Runs Blender with `args` (after the executable) and waits; the output goes to `log`.
bool runBlender(const std::string& exe, const std::vector<std::string>& args, const fs::path& log, double timeoutSeconds,
                std::string* err) {
    std::vector<std::string> all = {exe};
    all.insert(all.end(), args.begin(), args.end());
    {
        std::ofstream lf(log, std::ios::app);
        lf << "== " << Process::commandLine(all) << "\n";
    }
    std::string perr;
    auto p = Process::start(all, str(log), &perr);
    if (!p) {
        if (err) *err = "couldn't start Blender: " + perr;
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    while (p->running()) {
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > timeoutSeconds) {
            p->kill();
            if (err) *err = "Blender took too long (see " + str(log) + ")";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (p->exitCode() != 0) {
        if (err) *err = "Blender stopped with an error:\n" + tail(log) + "(log: " + str(log) + ")";
        return false;
    }
    return true;
}

std::string noBlender(const std::string& what) {
    return what + " needs Blender: install it from blender.org, or set STRATA_BLENDER (or the node's blender knob) to blender" +
#ifdef _WIN32
           std::string(".exe");
#else
           std::string();
#endif
}

}  // namespace

// ================================================================= units, job pieces
double blenderUnits(Light::Type t) {
    switch (t) {
        case Light::Directional: return M_PI;
        case Light::Area: return M_PI * M_PI;
        default: return 4 * M_PI * M_PI;
    }
}

json matrixJson(const M4& m) {
    json a = json::array();
    for (int r = 0; r < 4; ++r) a.push_back({m.m[r][0], m.m[r][1], m.m[r][2], m.m[r][3]});
    return a;
}

M4 cameraMatrix(const cam3d::Camera& c) {
    M4 m = M4::rotation(c.R);
    m.m[0][3] = c.C.x;
    m.m[1][3] = c.C.y;
    m.m[2][3] = c.C.z;
    return m;
}

json cameraKey(const cam3d::Camera& c) {
    return {{"matrix", matrixJson(blender::toBlender(cameraMatrix(c)))},
            {"focal", c.focal},
            {"haperture", c.haperture},
            {"vaperture", c.vaperture},
            {"near", c.nearClip}};
}

json lightProps(const Light& l) {
    json j = {{"type", Light::typeName(l.type)}, {"shadows", l.shadows}};
    switch (l.type) {
        case Light::Spot:
            j["cone"] = l.cone;
            j["penumbra"] = l.penumbra;
            j["radius"] = l.radius;
            break;
        case Light::Directional: j["angle"] = l.radius; break;
        case Light::Area:
            j["size"] = {l.sizeX, l.sizeY};
            j["disk"] = l.disk;
            break;
        default: j["radius"] = l.radius;
    }
    return j;
}

json lightKey(const geo::LightItem& li) {
    const V3& c = li.light.color;
    const double m = std::max({c.x, c.y, c.z, 0.0});
    json col = m > 0 ? json::array({c.x / m, c.y / m, c.z / m}) : json::array({1.0, 1.0, 1.0});
    return {{"matrix", matrixJson(blender::toBlender(li.xform))}, {"color", col}, {"energy", m * blenderUnits(li.light.type)}};
}

std::string writeMesh(const geo::Mesh& m, const std::string& dir) {
    const uint32_t n = (uint32_t)m.triangles();
    std::vector<float> uv(m.UV);
    uv.resize((size_t)n * 6, 0.5f);
    const bool normals = m.N.size() == (size_t)n * 9;
    uint64_t h = hashBytes(m.P.data(), m.P.size() * sizeof(float), hashString("mesh v2"));
    h = hashBytes(uv.data(), uv.size() * sizeof(float), h);
    if (normals) h = hashBytes(m.N.data(), m.N.size() * sizeof(float), h);
    fs::path p = u8(dir) / ("mesh_" + hex(h) + ".bin");
    std::error_code ec;
    if (fs::exists(p, ec)) return str(p);
    fs::create_directories(u8(dir), ec);
    const fs::path part = p.string() + ".part";
    {
        std::ofstream f(part, std::ios::binary);
        f.write((const char*)&n, 4);
        f.write((const char*)m.P.data(), (std::streamsize)((size_t)n * 9 * sizeof(float)));
        f.write((const char*)uv.data(), (std::streamsize)(uv.size() * sizeof(float)));
        if (normals) f.write((const char*)m.N.data(), (std::streamsize)(m.N.size() * sizeof(float)));
    }
    fs::rename(part, p, ec);
    return str(p);
}

std::shared_ptr<geo::Mesh> readMesh(const std::string& path, std::string* err) {
    std::ifstream f(u8(path), std::ios::binary);
    uint32_t n = 0;
    if (!f || !f.read((char*)&n, 4)) {
        if (err) *err = "can't read " + path;
        return nullptr;
    }
    auto m = std::make_shared<geo::Mesh>();
    m->P.resize((size_t)n * 9);
    m->UV.resize((size_t)n * 6);
    if (!f.read((char*)m->P.data(), (std::streamsize)(m->P.size() * sizeof(float))) ||
        !f.read((char*)m->UV.data(), (std::streamsize)(m->UV.size() * sizeof(float)))) {
        if (err) *err = path + " is cut short";
        return nullptr;
    }
    m->N.resize((size_t)n * 9);
    if (!f.read((char*)m->N.data(), (std::streamsize)(m->N.size() * sizeof(float)))) {
        for (size_t t = 0; t < n; ++t) {  // no normals in the file: the faces'
            const float* p = &m->P[t * 9];
            V3 a(p[0], p[1], p[2]), b(p[3], p[4], p[5]), c(p[6], p[7], p[8]);
            V3 nn = cam3d::normalize(cam3d::cross(b - a, c - a));
            for (int k = 0; k < 3; ++k) {
                m->N[t * 9 + k * 3] = (float)nn.x;
                m->N[t * 9 + k * 3 + 1] = (float)nn.y;
                m->N[t * 9 + k * 3 + 2] = (float)nn.z;
            }
        }
    }
    return m;
}

bool cacheNativeFrame(Imported& result, const geo::Mesh& mesh, int frame, int objects) {
    if (mesh.triangles() > INT32_MAX) return false;
    result.objects = std::max(result.objects, objects);
    result.triangles = std::max(result.triangles, (int)mesh.triangles());
    std::string filename;
    if (mesh.triangles()) {
        const auto file = u8(writeMesh(mesh, result.dir));
        std::error_code error;
        if (!fs::is_regular_file(file, error)) return false;
        filename = str(file.filename());
    }
    if (result.frames.empty() || filename != result.frames.rbegin()->second)
        result.frames.emplace(frame, std::move(filename));
    return true;
}

// ================================================================= reading geometry
const char* importScript() { return kStrataGeoImportScript; }

bool viaBlender(const std::string& path) {
    const std::string e = lower(fs::path(u8(path)).extension().string());
    return e == ".abc" || e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz" || e == ".fbx" || e == ".glb" ||
           e == ".gltf";
}

namespace {

std::mutex gImportsM, gRunM;
std::map<std::string, std::pair<std::string, std::shared_ptr<const Imported>>> gImports;  // path -> (key, reading)

// The file's identity: path, size and time (a new version reads again).
std::string fileKey(const std::string& path) {
    std::error_code ec;
    const fs::path p = u8(path);
    auto size = fs::file_size(p, ec);
    auto t = fs::last_write_time(p, ec);
    return path + "|" + std::to_string(size) + "|" + std::to_string((long long)t.time_since_epoch().count());
}
fs::path importDir(const std::string& key) {
    static const uint64_t script = hashString(kStrataGeoImportScript);
    return fs::path(u8(cacheDir("geo-import"))) / hex(hashString(key, script));
}

}  // namespace

#ifdef STRATA_HAVE_ASSIMP
std::shared_ptr<Imported> importStaticGltf(const std::string& path, const std::string& dir);
bool exportStaticFbx(const json& job, const std::string& part, std::string* error);
#endif

#ifdef STRATA_HAVE_ALEMBIC
std::shared_ptr<Imported> importAlembic(const std::string& path, const std::string& dir);
bool exportAlembic(const json& job, const std::string& part, std::string* error);
#endif

#ifdef STRATA_HAVE_OPENUSD
std::shared_ptr<Imported> importUsdGeometry(const std::string& path, const std::string& dir);
bool exportUsdGeometry(const json& job, const std::string& part, std::string* error);
#endif

std::shared_ptr<Imported> importFbxGeometry(const std::string& path, const std::string& dir);

std::shared_ptr<const Imported> import(const std::string& path, std::string* err) {
    std::error_code ec;
    if (!fs::is_regular_file(u8(path), ec)) {
        if (err) *err = "no such file: " + path;
        return nullptr;
    }
    const std::string key = fileKey(path);
    auto cached = [&]() -> std::shared_ptr<const Imported> {
        std::lock_guard<std::mutex> l(gImportsM);
        auto it = gImports.find(path);
        return it != gImports.end() && it->second.first == key ? it->second.second : nullptr;
    };
    if (auto im = cached()) return im;
    std::lock_guard<std::mutex> run(gRunM);  // one reading at a time
    if (auto im = cached()) return im;
    const fs::path dir = importDir(key), index = dir / "index.json";
    const auto extension = lower(u8(path).extension().string());
    std::shared_ptr<Imported> native;
#ifdef STRATA_HAVE_ASSIMP
    if (extension == ".gltf" || extension == ".glb")
        native = importStaticGltf(path, str(dir / "assimp"));
#endif
#ifdef STRATA_HAVE_ALEMBIC
    if (extension == ".abc")
        native = importAlembic(path, str(dir / "alembic"));
#endif
#ifdef STRATA_HAVE_OPENUSD
    if (extension == ".usd" || extension == ".usda" || extension == ".usdc" || extension == ".usdz")
        native = importUsdGeometry(path, str(dir / "usd"));
#endif
    if (extension == ".fbx")
        native = importFbxGeometry(path, str(dir / "ufbx"));
    if (native) {
        std::lock_guard<std::mutex> lock(gImportsM);
        gImports[path] = {key, native};
        return native;
    }
    if (!fs::exists(index, ec)) {
        const std::string exe = blender::findBlender("");
        if (exe.empty()) {
            if (err) *err = noBlender("reading " + fs::path(u8(path)).extension().string());
            return nullptr;
        }
        fs::create_directories(dir, ec);
        const fs::path script = dir / "strata_geo_import.py";
        std::ofstream(script, std::ios::binary) << kStrataGeoImportScript;
        if (!runBlender(exe, {"-b", "--factory-startup", "-noaudio", "--python-exit-code", "1", "-P", str(script), "--", path, str(dir),
                              str(platform::executableDir() / "alembic-tools" / "abcconvert.exe")},
                        dir / "blender.log", 1800, err))
            return nullptr;
    }
    std::ifstream in(index);
    json j = in ? json::parse(in, nullptr, false) : json();
    in.close();
    if (!j.is_object() || j.contains("error")) {
        if (err) *err = j.is_object() ? "Blender couldn't read " + path + ": " + j["error"].get<std::string>()
                                      : "Blender didn't read " + path + " (see " + str(dir / "blender.log") + ")";
        fs::remove(index, ec);  // try again next time
        return nullptr;
    }
    auto im = std::make_shared<Imported>();
    im->dir = str(dir);
    im->fps = j.value("fps", 0.0);
    im->first = j.value("first", 1);
    im->last = j.value("last", im->first);
    im->triangles = j.value("triangles", 0);
    im->objects = j.value("objects", 0);
    if (j.contains("frames") && j["frames"].is_object())
        for (auto& [k, v] : j["frames"].items()) im->frames[std::atoi(k.c_str())] = v.get<std::string>();
    if (j.contains("cameras") && j["cameras"].is_array()) im->cameras = j["cameras"];
    if (j.contains("lights") && j["lights"].is_array()) im->lights = j["lights"];
    std::lock_guard<std::mutex> l(gImportsM);
    gImports[path] = {key, im};
    return im;
}

void forget(const std::string& path) {
    {
        std::lock_guard<std::mutex> l(gImportsM);
        gImports.erase(path);
    }
    std::error_code ec;
    fs::remove_all(importDir(fileKey(path)), ec);
}

std::shared_ptr<const geo::Mesh> meshAt(const Imported& im, double frame, std::string* err) {
    static std::mutex m;
    static std::list<std::pair<std::string, std::shared_ptr<const geo::Mesh>>> lru;
    const int f = std::clamp((int)std::lround(frame), im.first, im.last);
    auto it = im.frames.upper_bound(f);
    if (it == im.frames.begin()) return std::make_shared<geo::Mesh>();
    --it;
    if (it->second.empty()) return std::make_shared<geo::Mesh>();  // nothing on this frame
    const std::string path = str(u8(im.dir) / u8(it->second));
    {
        std::lock_guard<std::mutex> l(m);
        for (auto i = lru.begin(); i != lru.end(); ++i)
            if (i->first == path) {
                lru.splice(lru.begin(), lru, i);
                return lru.front().second;
            }
    }
    auto mesh = readMesh(path, err);
    if (!mesh) return nullptr;
    std::lock_guard<std::mutex> l(m);
    lru.emplace_front(path, mesh);
    while (lru.size() > 8) lru.pop_back();
    return mesh;
}

// ================================================================= Camera / Light nodes from a file
namespace {

double r6(double v) { return std::round(v * 1e6) / 1e6; }
json curve(const std::vector<std::pair<double, double>>& kv) {
    bool same = true;
    for (auto& [f, v] : kv) same = same && std::fabs(v - kv[0].second) < 1e-9;
    if (same) return r6(kv[0].second);
    json keys = json::array();
    for (auto& [f, v] : kv) keys.push_back({f, r6(v)});
    return {{"keys", keys}, {"interp", "linear"}};
}
M3 rotationOf(const json& r) {
    M3 R;
    for (int a = 0; a < 3; ++a)
        for (int b = 0; b < 3; ++b) R.m[a][b] = r.at(a * 3 + b).get<double>();
    return cam3d::orthonormalize(R);
}
// translate / rotate (ZXY) keyed per frame from samples with "frame", "t", "R"
void transformParams(const json& frames, json& p) {
    std::vector<std::pair<double, double>> T[3], Rr[3];
    V3 prev;
    bool have = false;
    for (auto& s : frames) {
        const double f = s.value("frame", 1.0);
        auto t = s.value("t", std::vector<double>{0, 0, 0});
        if (t.size() < 3 || !s.contains("R") || s["R"].size() < 9) continue;
        V3 e = cam3d::matrixToEuler(rotationOf(s["R"]), "ZXY", have ? &prev : nullptr);
        prev = e;
        have = true;
        for (int k = 0; k < 3; ++k) {
            T[k].push_back({f, t[k]});
            Rr[k].push_back({f, e[k]});
        }
    }
    if (!have) return;
    p["translate"] = json::array({curve(T[0]), curve(T[1]), curve(T[2])});
    p["rotate"] = json::array({curve(Rr[0]), curve(Rr[1]), curve(Rr[2])});
    p["rot_order"] = "ZXY";
}

}  // namespace

json cameraNodeParams(const json& camera) {
    json j = camera;
    j["camera"] = camera.value("name", std::string("camera"));
    scene3d::ImportedScene s;
    json p = json::object();
    std::string err;
    if (!scene3d::readSceneJson(j, s, &err)) return p;
    scene3d::bakeToParams(s, "", p);
    for (const char* k : {"points", "camera_from", "import_file", "import_info", "far"}) p.erase(k);
    return p;
}

json lightNodeParams(const json& light) {
    json p = json::object();
    const std::string type = light.value("type", std::string("point"));
    const Light::Type t = type == "spot" ? Light::Spot : type == "directional" ? Light::Directional : type == "area" ? Light::Area : Light::Point;
    p["light_type"] = type;
    const json& frames = light.contains("frames") ? light["frames"] : json::array();
    transformParams(frames, p);
    // Preserve animated hue independently of energy and the peak channel.
    std::vector<std::pair<double, double>> I, rgb[3];
    for (auto& s : frames) {
        auto c = s.value("color", std::vector<double>{1, 1, 1});
        if (c.size() < 3) continue;
        const double e = s.value("energy", 0.0) / blenderUnits(t);
        const double m = std::max({c[0], c[1], c[2]});
        const double f = s.value("frame", 1.0);
        for (int i = 0; i < 3; ++i) rgb[i].push_back({f, m > 0 ? c[i] / m : 1.0});
        I.push_back({f, e * m});
    }
    p["color"] = I.empty() ? json::array({1.0, 1.0, 1.0, 1.0})
                           : json::array({curve(rgb[0]), curve(rgb[1]), curve(rgb[2]), 1.0});
    p["intensity"] = I.empty() ? json(1.0) : curve(I);
    if (light.contains("cone")) p["cone_angle"] = r6(light["cone"].get<double>());
    if (light.contains("penumbra")) p["penumbra"] = r6(light["penumbra"].get<double>());
    if (light.contains("radius")) p["radius"] = r6(light["radius"].get<double>());
    if (light.contains("angle")) p["angle"] = r6(light["angle"].get<double>());
    if (light.contains("size") && light["size"].is_array() && light["size"].size() >= 2)
        p["size"] = json::array({r6(light["size"][0].get<double>()), r6(light["size"][1].get<double>())});
    if (light.value("disk", false)) p["shape"] = "disk";
    if (!light.value("shadows", true)) p["cast_shadows"] = false;
    return p;
}

// ================================================================= WriteGeo
namespace {

class WriteGeoNode : public Node {
public:
    int maxInputs() const override { return 2; }
    std::string inputLabel(int i) const override { return i == 0 ? "scn" : "cam"; }
    Box dod(Engine&, double) override { return Box(); }
    ChannelSet channels(Engine&, double) override { return rgbaChannels(); }
    void render(RenderArgs&, Image& out) override { std::fill(out.data.begin(), out.data.end(), 0.0f); }
    bool isExecutable() const override { return !params.flag("disable", false); }

    std::string status() {
        std::lock_guard<std::mutex> l(m_);
        return status_;
    }

    void beginExecute(Engine&, double first, double last) override {
        std::lock_guard<std::mutex> l(m_);
        reset();
        std::string f = params.str("file", "");
        if (f.empty()) throw RenderError(name + ": no file to write (set the file knob to an .abc, .usd, .fbx or .blend)");
        out_ = comp ? comp->resolvePath(f) : f;
        ext_ = lower(fs::path(u8(out_)).extension().string());
        static const std::set<std::string> ok = {".abc", ".usd", ".usda", ".usdc", ".usdz", ".fbx", ".blend"};
        if (!ok.count(ext_)) throw RenderError(name + ": WriteGeo writes .abc, .usd, .usda, .usdc, .usdz, .fbx and .blend files, not " + out_);
#ifdef STRATA_HAVE_ALEMBIC
        if (ext_ != ".abc")
#endif
        {
            exe_ = blender::findBlender(params.str("blender", ""));
#ifdef STRATA_HAVE_ASSIMP
            if (ext_ != ".fbx")
#endif
#ifdef STRATA_HAVE_OPENUSD
            if (ext_ != ".usd" && ext_ != ".usda" && ext_ != ".usdc")
#endif
                if (exe_.empty()) throw RenderError(name + ": " + noBlender("WriteGeo"));
        }
        dir_ = fs::path(u8(cacheDir("writegeo"))) / ("job_" + stamp());
        std::error_code ec;
        fs::create_directories(dir_, ec);
        first_ = first;
        last_ = last;
        begun_ = true;
        status_ = "exporting...";
    }

    void execute(Engine& e, double f) override {
        std::lock_guard<std::mutex> l(m_);
        if (!begun_) throw RenderError(name + ": WriteGeo exports a range of frames: render it like a Write");
        geo::SceneData sd = input(0) ? geo::sceneOf(input(0), f, &e) : geo::SceneData();
        if (Node* c = input(1)) {
            bool have = false;
            for (auto& ci : sd.cameras) have = have || ci.node == c;
            if (!have)
                if (auto cam = cam3d::cameraAt(c, f)) sd.cameras.push_back({c, *cam});
        }
        const int fi = (int)std::lround(f);
        const std::string fk = std::to_string(fi);
        frames_.push_back(fi);
        if (params.flag("geometry", true)) {
            std::map<std::string, int> seen;
            for (auto& o : sd.objects) {
                if (!o.mesh || !o.mesh->triangles()) continue;
                std::string base = o.node ? o.node->name : "mesh";
                if (!o.part.empty()) base += "_" + o.part;
                const int k = seen[base]++;
                const std::string key = k ? base + "_" + std::to_string(k + 1) : base;
                if (!objects_.count(key)) order_.push_back(key);
                Obj& ob = objects_[key];
                ob.frames[fk] = matrixJson(blender::toBlender(o.xform));
                ob.mesh[fi] = meshPath(o.mesh);
                if (ob.texture.is_null() && params.flag("textures", true) && ext_ != ".abc" && o.mat.image &&
                    o.mat.kind != geo::Material::None)
                    exportTexture(e, o, key, f, ob);
            }
        }
        if (params.flag("cameras", true))
            for (auto& c : sd.cameras) {
                if (!c.node) continue;
                if (!cameras_.count(c.node->name)) camOrder_.push_back(c.node->name);
                cameras_[c.node->name][fk] = cameraKey(c.cam);
            }
        if (params.flag("lights", true))
            for (auto& li : sd.lights) {
                if (!li.node) continue;
                json& L = lights_[li.node->name];
                if (L.is_null()) {
                    lightOrder_.push_back(li.node->name);
                    L = lightProps(li.light);
                    L["name"] = li.node->name;
                    L["frames"] = json::object();
                }
                L["frames"][fk] = lightKey(li);
            }
        if (params.flag("axes", true))
            for (auto& a : sd.axes) {
                if (!a.node) continue;
                if (!empties_.count(a.node->name)) emptyOrder_.push_back(a.node->name);
                empties_[a.node->name][fk] = matrixJson(blender::toBlender(a.xform));
            }
    }

    void finishExecute(bool ok) override {
        std::unique_lock<std::mutex> l(m_);
        if (!begun_) return;
        begun_ = false;
        std::error_code ec;
        if (!ok || frames_.empty()) {
            status_ = ok ? "nothing exported" : "not exported (the render stopped)";
            fs::remove_all(dir_, ec);
            return;
        }
        json j = buildJob();
        const size_t nObj = j["objects"].size(), nCam = j["cameras"].size(), nLight = j["lights"].size(), nAxes = j["empties"].size();
        if (nObj + nCam + nLight + nAxes == 0) {
            status_ = "nothing to export: connect a Scene, geometry, a camera or a light";
            fs::remove_all(dir_, ec);
            throw RenderError(name + ": " + status_);
        }
        const fs::path job = dir_ / "job.json", script = dir_ / "strata_bridge.py", log = dir_ / "blender.log";
        fs::create_directories(fs::path(u8(out_)).parent_path(), ec);
        const std::string exe = exe_, out = out_, ext = ext_;
        l.unlock();  // The export may take a while: the panel can still read the status.
        std::string err;
        bool done = false;
        bool attemptedNative = false;
        auto part = u8(out);
        part.replace_extension("." + stamp() + ".part" + ext);
#ifdef STRATA_HAVE_ALEMBIC
        if (ext == ".abc") {
            attemptedNative = true;
            done = exportAlembic(j, str(part), &err);
        }
#endif
#ifdef STRATA_HAVE_OPENUSD
        if ((ext == ".usd" || ext == ".usda" || ext == ".usdc") && j["lights"].empty() &&
            std::none_of(j["objects"].begin(), j["objects"].end(), [](const json& mesh) { return mesh.contains("texture"); })) {
            attemptedNative = true;
            done = exportUsdGeometry(j, str(part), &err);
        }
#endif
#ifdef STRATA_HAVE_ASSIMP
        if (ext == ".fbx" && j["first"] == j["last"] && !j["objects"].empty() &&
            j["lights"].empty() && j["cameras"].empty() && j["empties"].empty() &&
            std::none_of(j["objects"].begin(), j["objects"].end(), [](const json& mesh) { return mesh.contains("texture"); })) {
            attemptedNative = true;
            done = exportStaticFbx(j, str(part), &err);
        }
#endif
        if (attemptedNative) {
            if (done) {
                fs::rename(part, u8(out), ec);
                done = !ec;
                if (!done) err = "Could not publish the geometry output: " + ec.message();
            }
            if (!done) fs::remove(part, ec);
        } else if (exe.empty()) {
            err = noBlender("Exporting this scene as " + ext);
        } else {
            std::ofstream(job) << j.dump(1);
            std::ofstream(script, std::ios::binary) << blender::bridgeScript();
            done = runBlender(exe, {"-b", "--factory-startup", "-noaudio", "--python-exit-code", "1", "-P", str(script), "--", str(job)},
                              log, 3600, &err) && fs::exists(u8(out), ec);
        }
        l.lock();
        if (!done) {
            status_ = "error: " + (err.empty() ? "Blender wrote nothing (log: " + str(log) + ")" : err);
            throw RenderError(name + ": " + status_.substr(7));
        }
        auto count = [](size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
        status_ = "wrote " + fs::path(u8(out)).filename().string() + ": " + count(nObj, "mesh", "meshes") + ", " +
                  count(nCam, "camera", "cameras") + ", " + count(nLight, "light", "lights") +
                  (nAxes ? ", " + count(nAxes, "axis", "axes") : "") + ", frames " + std::to_string(frames_.front()) + "-" +
                  std::to_string(frames_.back());
        fs::remove_all(dir_, ec);
    }

private:
    struct Obj {
        json frames = json::object();       // frame -> matrix
        std::map<int, std::string> mesh;    // frame -> mesh file
        json texture, projection;
    };
    std::mutex m_;
    bool begun_ = false;
    double first_ = 1, last_ = 1;
    std::string out_, ext_, exe_, status_;
    fs::path dir_;
    std::vector<int> frames_;
    std::map<std::string, Obj> objects_;
    std::vector<std::string> order_, camOrder_, lightOrder_, emptyOrder_;
    std::map<std::string, json> cameras_, lights_, empties_;
    std::map<const geo::Mesh*, std::pair<std::shared_ptr<const geo::Mesh>, std::string>> meshes_;

    void reset() {
        frames_.clear();
        objects_.clear();
        order_.clear();
        camOrder_.clear();
        lightOrder_.clear();
        emptyOrder_.clear();
        cameras_.clear();
        lights_.clear();
        empties_.clear();
        meshes_.clear();
    }

    std::string meshPath(const std::shared_ptr<const geo::Mesh>& m) {
        auto it = meshes_.find(m.get());
        if (it != meshes_.end()) return it->second.second;
        std::string p = writeMesh(*m, str(dir_));
        meshes_[m.get()] = {m, p};
        return p;
    }

    // The object's texture as an EXR beside the file (linear Rec.709, premultiplied), at the first frame it's seen.
    void exportTexture(Engine& e, const geo::Object& o, const std::string& key, double f, Obj& ob) {
        Node* img = o.mat.image;
        std::error_code ec;
        const fs::path outp = u8(out_);
        const fs::path dir = outp.parent_path() / (outp.stem().string() + "_textures");
        fs::create_directories(dir, ec);
        std::string safe;
        for (char c : key) safe += std::isalnum((unsigned char)c) || c == '_' || c == '-' ? c : '_';
        const fs::path p = dir / (safe + ".exr");
        try {
            Format tf = img->format(e, f);
            ImagePtr im = e.renderRegion(img, f, tf.box());
            Image rgba(tf.box(), rgbaChannels());
            rgba.copyFrom(*im);
            if (img->type != "Project3D" && channelIndex(im->channels, "A") < 0)
                for (size_t i = 3; i < rgba.data.size(); i += 4) rgba.data[i] = 1.0f;
            std::string err;
            auto t = color::convert(color::configOf(comp), color::workingOf(comp), color::kLinearRec709, &err);
            if (t && !t->identity) color::apply(*t, rgba, true);
            ExrWriteOptions wo;
            wo.type = ExrPixelType::Half;
            writeExr(str(p), rgba, tf, wo);
            ob.texture = {{"path", str(p)}};
            if (o.mat.kind == geo::Material::Projection) {
                const cam3d::Camera& c = o.mat.camera;
                ob.projection = {{"matrix", matrixJson(blender::toBlender(cameraMatrix(c)))},
                                 {"fx", c.focal / c.haperture},
                                 {"fy", c.focal / c.haperture * tf.width / std::max(1, tf.height)}};
            }
        } catch (const RenderCancelled&) {
            throw;
        } catch (const std::exception&) {
            ob.texture = json::object();  // no texture (tried once)
        }
    }

    json buildJob() {
        json j;
        j["mode"] = "export";
        j["out"] = out_;
        j["first"] = frames_.front();
        j["last"] = frames_.back();
        j["fps"] = comp ? comp->fps : 24.0;
        j["width"] = comp ? comp->format.width : 1920;
        j["height"] = comp ? comp->format.height : 1080;
        j["frame_offset"] = (int)params.num("frame_offset", first_, 0);
        json objs = json::array();
        for (auto& key : order_) {
            Obj& ob = objects_[key];
            std::vector<std::string> shapes;  // the meshes it has, in order
            for (auto& [f, m] : ob.mesh)
                if (std::find(shapes.begin(), shapes.end(), m) == shapes.end()) shapes.push_back(m);
            const bool always = ob.mesh.size() == frames_.size();
            for (size_t s = 0; s < shapes.size(); ++s) {
                json oj;
                oj["name"] = shapes.size() == 1 ? key : key + "_" + std::to_string(s + 1);
                oj["mesh"] = shapes[s];
                oj["mode"] = "visible";
                oj["shader"] = "principled";
                oj["frames"] = ob.frames;
                if (ob.texture.is_object() && ob.texture.contains("path")) oj["texture"] = ob.texture;
                if (ob.projection.is_object()) oj["projection"] = ob.projection;
                if (shapes.size() > 1 || !always) {  // shown only on its frames
                    json vis = json::object();
                    for (int f : frames_) {
                        auto it = ob.mesh.find(f);
                        vis[std::to_string(f)] = it != ob.mesh.end() && it->second == shapes[s];
                    }
                    oj["visible"] = vis;
                }
                objs.push_back(oj);
            }
        }
        j["objects"] = objs;
        json cams = json::array();
        for (auto& n : camOrder_) cams.push_back({{"name", n}, {"frames", cameras_[n]}});
        j["cameras"] = cams;
        json ls = json::array();
        for (auto& n : lightOrder_) ls.push_back(lights_[n]);
        j["lights"] = ls;
        json es = json::array();
        for (auto& n : emptyOrder_) es.push_back({{"name", n}, {"frames", empties_[n]}});
        j["empties"] = es;
        return j;
    }
};

}  // namespace

std::string status(Node* n) {
    if (auto* w = dynamic_cast<WriteGeoNode*>(n)) return w->status();
    return "";
}

void registerNodes() { NodeRegistry::instance().add("WriteGeo", [] { return std::make_unique<WriteGeoNode>(); }); }

}  // namespace strata::geoexchange
