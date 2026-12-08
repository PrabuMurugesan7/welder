#include "Cryptomatte.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>

#include "../core/Engine.h"
#include "nlohmann/json.hpp"

namespace strata::crypto {

uint32_t murmur3(const std::string& s, uint32_t seed) {
    const uint8_t* data = (const uint8_t*)s.data();
    const int len = (int)s.size(), nblocks = len / 4;
    uint32_t h = seed;
    const uint32_t c1 = 0xcc9e2d51, c2 = 0x1b873593;
    auto rotl = [](uint32_t x, int r) { return (x << r) | (x >> (32 - r)); };
    for (int i = 0; i < nblocks; ++i) {
        uint32_t k;
        std::memcpy(&k, data + i * 4, 4);  // little-endian, as the reference
        k *= c1;
        k = rotl(k, 15);
        k *= c2;
        h ^= k;
        h = rotl(h, 13);
        h = h * 5 + 0xe6546b64;
    }
    const uint8_t* tail = data + nblocks * 4;
    uint32_t k1 = 0;
    switch (len & 3) {
        case 3: k1 ^= tail[2] << 16; [[fallthrough]];
        case 2: k1 ^= tail[1] << 8; [[fallthrough]];
        case 1:
            k1 ^= tail[0];
            k1 *= c1;
            k1 = rotl(k1, 15);
            k1 *= c2;
            h ^= k1;
    }
    h ^= (uint32_t)len;
    h ^= h >> 16;
    h *= 0x85ebca6b;
    h ^= h >> 13;
    h *= 0xc2b2ae35;
    h ^= h >> 16;
    return h;
}

float idOf(const std::string& name) {
    uint32_t h = murmur3(name);
    uint32_t exp = (h >> 23) & 255;
    if (exp == 0 || exp == 255) h ^= 1u << 23;  // no denormals, infinities or NaNs
    float f;
    std::memcpy(&f, &h, 4);
    return f;
}

uint32_t bitsOf(float id) {
    uint32_t b;
    std::memcpy(&b, &id, 4);
    return b;
}

std::string hexOf(float id) {
    char b[16];
    std::snprintf(b, sizeof b, "%08x", bitsOf(id));
    return b;
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\n\r"), b = s.find_last_not_of(" \t\n\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> splitList(const std::string& list) {
    // comma separated; names may be quoted ("a, b") to hold commas
    std::vector<std::string> out;
    std::string cur;
    bool q = false;
    for (char c : list) {
        if (c == '"') { q = !q; continue; }
        if (c == ',' && !q) {
            if (!trim(cur).empty()) out.push_back(trim(cur));
            cur.clear();
        } else
            cur += c;
    }
    if (!trim(cur).empty()) out.push_back(trim(cur));
    return out;
}

std::string joinList(const std::vector<std::string>& items) {
    std::string s;
    for (auto& i : items) {
        if (!s.empty()) s += ", ";
        s += i.find(',') != std::string::npos ? "\"" + i + "\"" : i;
    }
    return s;
}

bool entryId(const std::string& e, float& id) {
    if (e.size() == 10 && e.front() == '<' && e.back() == '>') {
        uint32_t b = (uint32_t)std::strtoul(e.substr(1, 8).c_str(), nullptr, 16);
        std::memcpy(&id, &b, 4);
        return true;
    }
    if (e.empty()) return false;
    id = idOf(e);
    return true;
}

namespace {
std::mutex gM;
std::map<uint32_t, std::pair<std::string, std::string>> gNames;  // id bits -> (name, layer)
}  // namespace

void registerMetadata(const std::map<std::string, std::string>& md) {
    // cryptomatte/<key>/name = layer name; cryptomatte/<key>/manifest = {"name": "hex", ...}
    std::map<std::string, std::string> layerOf;
    for (auto& [k, v] : md)
        if (k.rfind("cryptomatte/", 0) == 0 && k.size() > 5 && k.compare(k.size() - 5, 5, "/name") == 0)
            layerOf[k.substr(12, k.size() - 17)] = v;
    for (auto& [k, v] : md) {
        if (k.rfind("cryptomatte/", 0) != 0 || k.size() < 9 || k.compare(k.size() - 9, 9, "/manifest") != 0) continue;
        std::string key = k.substr(12, k.size() - 21);
        std::string layer = layerOf.count(key) ? layerOf[key] : "";
        try {
            auto j = nlohmann::json::parse(v);
            std::lock_guard<std::mutex> l(gM);
            for (auto& [name, hex] : j.items()) {
                if (!hex.is_string()) continue;
                uint32_t b = (uint32_t)std::strtoul(hex.get<std::string>().c_str(), nullptr, 16);
                gNames[b] = {name, layer};
            }
        } catch (...) {
        }
    }
}

std::string nameFor(float id) {
    std::lock_guard<std::mutex> l(gM);
    auto it = gNames.find(bitsOf(id));
    return it != gNames.end() ? it->second.first : "<" + hexOf(id) + ">";
}

std::vector<std::pair<std::string, float>> knownNames(const std::string& layer) {
    std::vector<std::pair<std::string, float>> out;
    std::lock_guard<std::mutex> l(gM);
    for (auto& [b, nl] : gNames) {
        if (!layer.empty() && !nl.second.empty()) {
            std::string a = nl.second, c = layer;
            for (auto& ch : a) ch = (char)std::tolower((unsigned char)ch);
            for (auto& ch : c) ch = (char)std::tolower((unsigned char)ch);
            a.erase(std::remove(a.begin(), a.end(), '_'), a.end());
            c.erase(std::remove(c.begin(), c.end(), '_'), c.end());
            if (a.find(c) == std::string::npos && c.find(a) == std::string::npos) continue;
        }
        float f;
        std::memcpy(&f, &b, 4);
        out.emplace_back(nl.first, f);
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {
std::string normName(std::string s) {  // case and '_' blind: crypto_object == CryptoObject == cryptoobject
    for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
    s.erase(std::remove(s.begin(), s.end(), '_'), s.end());
    return s;
}

Layer layerAt(const ChannelSet& cs, const std::string& prefix) {  // prefix: the channel name before "00."
    Layer L;
    for (int i = 0; i < 32; ++i) {
        char base[160];
        std::snprintf(base, sizeof base, "%s%02d.", prefix.c_str(), i);
        std::string b = base;
        auto at = [&](const char* up, const char* lo) {
            int k = channelIndex(cs, b + up);
            return k >= 0 ? k : channelIndex(cs, b + lo);
        };
        int r = at("R", "r"), g = at("G", "g"), bl = at("B", "b"), a = at("A", "a");
        if (r < 0 || g < 0) break;
        L.id.push_back(r);
        L.cov.push_back(g);
        if (bl >= 0 && a >= 0) {
            L.id.push_back(bl);
            L.cov.push_back(a);
        }
    }
    return L;
}
}  // namespace

void CoverageRanks::add(const float* pixel, const Layer& layer, float weight) {
    for (size_t k = 0; k < layer.id.size(); ++k) {
        const float coverage = weight * pixel[layer.cov[k]];
        if (!(coverage > 0) || !std::isfinite(coverage)) continue;
        const float id = pixel[layer.id[k]];
        const uint32_t bits = bitsOf(id);
        auto found = std::find_if(ranks.begin(), ranks.end(), [bits](const Rank& r) { return r.bits == bits; });
        if (found == ranks.end()) ranks.push_back({bits, id, coverage});
        else found->coverage += coverage;
    }
}

void CoverageRanks::write(float* pixel, const Layer& layer, float normalization) {
    std::sort(ranks.begin(), ranks.end(), [](const Rank& a, const Rank& b) {
        return a.coverage != b.coverage ? a.coverage > b.coverage : a.bits < b.bits;
    });
    for (size_t k = 0; k < layer.id.size(); ++k) {
        pixel[layer.id[k]] = k < ranks.size() ? ranks[k].id : 0;
        pixel[layer.cov[k]] = k < ranks.size() ? ranks[k].coverage * normalization : 0;
    }
    ranks.clear();
}

Layer findLayer(const ChannelSet& cs, const std::string& layer) {
    // Exact name first (Blender, Welder's own renders: cryptoobject00.R), then the
    // spellings other renderers write: Arnold crypto_object00.R, V-Ray / Redshift
    // CryptoObject00.R, and multi-layer paths such as ViewLayer.CryptoObject00.R.
    Layer L = layerAt(cs, layer);
    if (!L.id.empty()) return L;
    const std::string want = normName(layer);
    for (auto& c : cs) {
        auto dot = c.rfind('.');
        if (dot == std::string::npos || dot < 2) continue;
        std::string pre = c.substr(0, dot);
        if (pre.compare(pre.size() - 2, 2, "00") != 0) continue;
        pre.resize(pre.size() - 2);
        std::string n = normName(pre), tail = n.substr(n.rfind('.') == std::string::npos ? 0 : n.rfind('.') + 1);
        if (tail != want) continue;
        L = layerAt(cs, pre);
        if (!L.id.empty()) return L;
    }
    return L;
}

bool topId(const float* px, const Layer& L, float& id) {
    float best = 0;
    bool any = false;
    for (size_t r = 0; r < L.id.size(); ++r)
        if (px[L.cov[r]] > best) {
            best = px[L.cov[r]];
            id = px[L.id[r]];
            any = true;
        }
    return any;
}

std::vector<std::string> declaredLayers(const nlohmann::json& metadata) {
    std::vector<std::string> layers;
    for (const auto& [key, value] : metadata.items()) {
        if ((key.rfind("exr/cryptomatte/", 0) == 0 || key.rfind("cryptomatte/", 0) == 0) &&
            key.compare(key.size() - 5, 5, "/name") == 0 && value.is_string())
            layers.push_back(value.get<std::string>());
    }
    return layers;
}

bool hasRankedChannels(const ChannelSet& cs) {
    for (const auto& name : cs) {
        const auto dot = name.rfind('.');
        if (dot > 2 && dot != std::string::npos && name.compare(dot - 2, 2, "00") == 0 &&
            !layerAt(cs, name.substr(0, dot - 2)).id.empty()) return true;
    }
    return false;
}

std::vector<std::string> layerNames(const ChannelSet& cs, const std::vector<std::string>& declared) {
    std::vector<std::string> names;
    for (const auto& channel : cs) {
        const auto dot = channel.rfind('.');
        if (dot == std::string::npos || dot < 3 || channel.compare(dot - 2, 2, "00") != 0) continue;
        const std::string prefix = channel.substr(0, dot - 2);
        const std::string normalized = normName(prefix);
        const auto tail = normalized.substr(normalized.rfind('.') + 1);
        const bool isCrypto = tail.find("crypto") != std::string::npos || tail == "actorhitproxymask" ||
                              std::find(declared.begin(), declared.end(), prefix) != declared.end();
        if (!isCrypto) continue;  // numbered beauty/AOV layers must still filter as image data
        if (std::find(names.begin(), names.end(), prefix) == names.end() && !layerAt(cs, prefix).id.empty())
            names.push_back(prefix);
    }
    std::sort(names.begin(), names.end());
    return names;
}

ImagePtr previewImage(const Image& src, const std::string& layer, const std::string& matteList) {
    const Layer ranks = findLayer(src.channels, layer);
    if (ranks.id.empty()) return nullptr;
    std::vector<uint32_t> selected;
    for (const auto& entry : splitList(matteList)) {
        float id;
        if (entryId(entry, id)) selected.push_back(bitsOf(id));
    }
    std::sort(selected.begin(), selected.end());
    auto out = std::make_shared<Image>(src.bounds, rgbaChannels());
    const int rgb[] = {src.ch("R"), src.ch("G"), src.ch("B")};
    for (int y = src.bounds.y1; y < src.bounds.y2; ++y)
        for (int x = src.bounds.x1; x < src.bounds.x2; ++x) {
            const float* p = src.px(x, y);
            float* q = out->px(x, y);
            const float grey = 0.5f * (0.2126f * (rgb[0] < 0 ? 0 : p[rgb[0]]) +
                                      0.7152f * (rgb[1] < 0 ? 0 : p[rgb[1]]) +
                                      0.0722f * (rgb[2] < 0 ? 0 : p[rgb[2]]));
            q[0] = q[1] = q[2] = grey;
            q[3] = 1;
            float matte = 0;
            for (size_t r = 0; r < ranks.id.size(); ++r) {
                const float coverage = p[ranks.cov[r]];
                if (!(coverage > 0)) continue;
                const uint32_t bits = bitsOf(p[ranks.id[r]]);
                const bool hit = std::binary_search(selected.begin(), selected.end(), bits);
                const float weight = coverage * (hit ? 0.8f : 0.28f);
                for (int c = 0; c < 3; ++c) q[c] += weight * ((bits >> (8 * c)) & 255) / 255.0f;
                if (hit) matte += coverage;
            }
            q[0] += 0.3f * std::clamp(matte, 0.0f, 1.0f);
            q[1] += 0.3f * std::clamp(matte, 0.0f, 1.0f);
        }
    return out;
}

// ------------------------------------------------------------------ the keyer
namespace {

class CryptomatteNode : public Node {
public:
    // a second input, "ids": the cryptomatte layers come from there (another file of the same shot),
    // the picture from the first
    int maxInputs() const override { return 2; }
    std::string inputLabel(int i) const override { return i == 1 ? "ids" : ""; }
    ChannelSet channels(Engine& e, double f) override {
        ChannelSet c = input(0) ? e.channels(input(0), f) : rgbaChannels();
        c = unionChannels(c, rgbaChannels());
        if (params.str("output", "alpha") == "matte channel") c = unionChannels(c, {"matte.A"});
        return c;
    }
    void render(RenderArgs& a, Image& out) override {
        std::fill(out.data.begin(), out.data.end(), 0.0f);
        if (!input(0)) return;
        out.copyFrom(*a.fetch(input(0), a.region));
        ImagePtr src = a.fetch(input(1) ? input(1) : input(0), a.region);
        std::string layer = params.str("layer", "cryptoobject");
        Layer L = findLayer(src->channels, layer);
        if (L.id.empty())
        {
            std::string seen;  // name the cryptomatte-looking layers the input does have
            for (auto& c : src->channels) {
                auto p = c.find("00.");
                if (p == std::string::npos || normName(c).find("crypto") == std::string::npos) continue;
                std::string l = c.substr(0, p);
                if (seen.find(l) == std::string::npos) seen += (seen.empty() ? "" : ", ") + l;
            }
            throw RenderError(name + ": the input has no " + layer + "00 channels" +
                              (seen.empty() ? std::string(" (enable cryptomatte on the render, and pick its layer)")
                                            : " (it has: " + seen + "; pick it in the layer menu)"));
        }
        std::vector<uint32_t> ids;
        for (auto& e : splitList(params.str("matte_list", ""))) {
            float id;
            if (entryId(e, id)) ids.push_back(bitsOf(id));
        }
        std::sort(ids.begin(), ids.end());
        const bool inv = params.flag("invert", false), preview = params.flag("preview", false);
        const std::string mode = params.str("output", "alpha");
        const int A = out.ch("A"), M = out.ch("matte.A"), R = out.ch("R"), G = out.ch("G"), B = out.ch("B");
        const int sn = src->nch(), on = out.nch();
        for (int y = a.region.y1; y < a.region.y2; ++y)
            for (int x = a.region.x1; x < a.region.x2; ++x) {
                const float* s = src->px(x, y);
                float* o = out.px(x, y);
                float m = 0;
                float col[3] = {0, 0, 0};
                for (size_t r = 0; r < L.id.size(); ++r) {
                    float cov = s[L.cov[r]];
                    if (cov <= 0) continue;
                    uint32_t b = bitsOf(s[L.id[r]]);
                    bool hit = std::binary_search(ids.begin(), ids.end(), b);
                    if (hit) m += cov;
                    if (preview) {  // a colour per id, from its bits
                        float k = hit ? 1.0f : 0.35f;
                        col[0] += cov * k * ((b & 0xff) / 255.0f);
                        col[1] += cov * k * (((b >> 8) & 0xff) / 255.0f);
                        col[2] += cov * k * (((b >> 16) & 0xff) / 255.0f);
                    }
                }
                m = std::clamp(m, 0.0f, 1.0f);
                if (inv) m = 1 - m;
                if (mode == "matte channel") o[M] = m;
                else if (mode == "premultiplied rgba") {  // the matte as alpha, colour cut out by it
                    for (int c : {R, G, B})
                        if (c >= 0) o[c] *= m;
                    if (A >= 0) o[A] = m;
                } else if (A >= 0)
                    o[A] = m;
                if (preview && R >= 0 && G >= 0 && B >= 0) {
                    float base = 0.2126f * o[R] + 0.7152f * o[G] + 0.0722f * o[B];
                    o[R] = 0.5f * base + col[0] * 0.8f + (m > 0 ? 0.3f * m : 0);
                    o[G] = 0.5f * base + col[1] * 0.8f + (m > 0 ? 0.3f * m : 0);
                    o[B] = 0.5f * base + col[2] * 0.8f;
                }
                (void)sn;
                (void)on;
            }
    }
};

}  // namespace

}  // namespace strata::crypto

namespace strata {
void registerCryptomatteNode() {
    NodeRegistry::instance().add("Cryptomatte", [] { return std::make_unique<crypto::CryptomatteNode>(); });
}
}  // namespace strata
