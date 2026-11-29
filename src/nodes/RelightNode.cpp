// Relight: light a CG render again in comp, from its normals and position passes.
//
// Up to three lights (point or directional, with colour, intensity and falloff) shade each
// pixel from its surface normal (N) and position (P): diffuse (Lambert) and specular (Blinn)
// light, seen from the camera position. The result is added to the image, multiplies an albedo
// pass (a fresh diffuse lighting), or comes out alone, to grade and merge as a light pass.
// Normals can be world or camera space; a camera-space normal is lit by lights given in camera
// space too (the camera at the origin looking down -Z).
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "../core/Engine.h"
#include "NodeUtils.h"

namespace strata {

namespace {

using V3 = std::array<double, 3>;
inline V3 sub(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline double dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline double len(const V3& a) { return std::sqrt(dot(a, a)); }
inline V3 norm(const V3& a) {
    const double l = len(a);
    return l > 1e-12 ? V3{a[0] / l, a[1] / l, a[2] / l} : V3{0, 0, 0};
}

// a layer's three channels: "N" -> N.R N.G N.B (or N.X N.Y N.Z, N.x N.y N.z); -1 when absent
std::array<int, 3> layerChannels(const Image& img, const std::string& layer) {
    for (const auto& names : {std::array<const char*, 3>{"R", "G", "B"}, {"X", "Y", "Z"}, {"x", "y", "z"}, {"red", "green", "blue"}}) {
        std::array<int, 3> c{img.ch(layer + "." + names[0]), img.ch(layer + "." + names[1]), img.ch(layer + "." + names[2])};
        if (c[0] >= 0 && c[1] >= 0 && c[2] >= 0) return c;
    }
    if (layer == "rgb" || layer == "rgba") return {img.ch("R"), img.ch("G"), img.ch("B")};
    return {-1, -1, -1};
}

struct Light {
    bool on = false, directional = false;
    V3 pos{0, 0, 0}, dir{0, 0, -1}, color{1, 1, 1};
    double intensity = 1, specular = 0.5, shininess = 32;
    int falloff = 2;  // 0 none, 1 linear, 2 quadratic
};

class RelightNode : public Node {
public:
    int maxInputs() const override { return 2; }
    std::string inputLabel(int i) const override { return i == 1 ? "mask" : ""; }

    void render(RenderArgs& a, Image& out) override {
        ImagePtr src = a.fetch(input(0), a.region);
        out.copyFrom(*src);
        const auto N = layerChannels(*src, params.str("normal", "N"));
        const auto P = layerChannels(*src, params.str("position", "P"));
        if (N[0] < 0) throw RenderError(name + ": no normals layer '" + params.str("normal", "N") + "' in the input");
        const std::string mode = params.str("output", "add");
        const bool needP = true;
        if (needP && P[0] < 0) throw RenderError(name + ": no position layer '" + params.str("position", "P") + "' in the input");
        const std::string albedoLayer = params.str("albedo", "");
        const auto A = albedoLayer.empty() ? std::array<int, 3>{src->ch("R"), src->ch("G"), src->ch("B")} : layerChannels(*src, albedoLayer);
        if (!albedoLayer.empty() && A[0] < 0) throw RenderError(name + ": no albedo layer '" + albedoLayer + "' in the input");
        const int r = out.ch("R"), g = out.ch("G"), b = out.ch("B"), alpha = src->ch("A");
        if (r < 0 || g < 0 || b < 0) return;

        std::array<Light, 3> lights;
        for (int i = 0; i < 3; ++i) {
            const std::string k = "light" + std::to_string(i + 1);
            Light& L = lights[i];
            L.on = params.flag(k, i == 0);
            if (!L.on) continue;
            L.directional = params.str(k + "_type", "point") == "directional";
            L.pos = params.vec<3>(k + "_position", a.frame, {0, 2, 2});
            L.dir = norm(params.vec<3>(k + "_direction", a.frame, {0, -1, -1}));
            L.color = params.vec<3>(k + "_color", a.frame, {1, 1, 1});
            L.intensity = params.num(k + "_intensity", a.frame, 1.0);
            L.specular = params.num(k + "_specular", a.frame, 0.5);
            L.shininess = std::max(1.0, params.num(k + "_shininess", a.frame, 32));
            const std::string f = params.str(k + "_falloff", "quadratic");
            L.falloff = f == "none" ? 0 : f == "linear" ? 1 : 2;
        }
        const V3 eye = params.vec<3>("camera", a.frame, {0, 0, 5});
        const double ambient = params.num("ambient", a.frame, 0.0);
        const bool flipNormals = params.flag("flip_normals", false);
        const double mix = std::clamp(params.num("mix", a.frame, 1.0), 0.0, 1.0);

        MaskMix mm = MaskMix::setup(a, this, 1);
        for (int y = out.bounds.y1; y < out.bounds.y2; ++y)
            for (int x = out.bounds.x1; x < out.bounds.x2; ++x) {
                const float* s = src->px(x, y);
                float* o = out.px(x, y);
                const double cover = alpha >= 0 ? s[alpha] : 1.0;
                if (cover <= 0) continue;
                // passes are premultiplied: divide by coverage for the surface's own values
                const double inv = cover > 1e-6 ? 1.0 / cover : 0.0;
                V3 n = norm({s[N[0]] * inv, s[N[1]] * inv, s[N[2]] * inv});
                if (flipNormals) n = {-n[0], -n[1], -n[2]};
                if (len(n) == 0) continue;
                const V3 p{s[P[0]] * inv, s[P[1]] * inv, s[P[2]] * inv};
                const V3 view = norm(sub(eye, p));
                V3 diffuse{ambient, ambient, ambient}, spec{0, 0, 0};
                for (const Light& L : lights) {
                    if (!L.on) continue;
                    V3 l;
                    double atten = L.intensity;
                    if (L.directional) {
                        l = {-L.dir[0], -L.dir[1], -L.dir[2]};
                    } else {
                        const V3 d = sub(L.pos, p);
                        const double dist = std::max(1e-6, len(d));
                        l = {d[0] / dist, d[1] / dist, d[2] / dist};
                        if (L.falloff == 1) atten /= dist;
                        else if (L.falloff == 2) atten /= dist * dist;
                    }
                    const double ndl = dot(n, l);
                    if (ndl <= 0) continue;
                    const V3 h = norm({l[0] + view[0], l[1] + view[1], l[2] + view[2]});
                    const double sp = L.specular * std::pow(std::max(0.0, dot(n, h)), L.shininess);
                    for (int c = 0; c < 3; ++c) {
                        diffuse[c] += L.color[c] * atten * ndl;
                        spec[c] += L.color[c] * atten * sp;
                    }
                }
                double w = mix;
                if (mm.active()) w *= mm.weight(x, y);
                const int rgb[3] = {r, g, b};
                for (int c = 0; c < 3; ++c) {
                    const double albedo = A[c] >= 0 ? s[A[c]] : 0.0;  // premultiplied, as the image is
                    double lit;
                    if (mode == "light only") lit = (diffuse[c] + spec[c]) * cover;
                    else if (mode == "multiply albedo") lit = albedo * diffuse[c] + spec[c] * cover;
                    else lit = s[rgb[c]] + albedo * diffuse[c] + spec[c] * cover;  // add
                    o[rgb[c]] = (float)(s[rgb[c]] + (lit - s[rgb[c]]) * w);
                }
            }
    }
};

}  // namespace

void registerRelightNode() {
    NodeRegistry::instance().add("Relight", [] { return std::make_unique<RelightNode>(); });
}

}  // namespace strata
