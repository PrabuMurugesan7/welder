#include "OiioIO.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

#include "../core/Node.h"

#ifdef STRATA_HAVE_OIIO
#include <OpenImageIO/imageio.h>
#endif

namespace strata::oiio {

#ifndef STRATA_HAVE_OIIO

bool available() { return false; }
bool canRead(const std::string&) { return false; }
const std::vector<std::string>& extensions() {
    static const std::vector<std::string> none;
    return none;
}
raster::Raster read(const std::string& path) {
    throw RenderError("cannot read " + path + ": this build has no OpenImageIO (configure with -DSTRATA_OIIO_DIR)");
}
std::string version() { return ""; }

#else

bool available() { return true; }

const std::vector<std::string>& extensions() {
    // "tiff:tif,tiff,tx;jpeg:jpg,jpe,jpeg;..." -> every extension
    static const std::vector<std::string> list = [] {
        std::vector<std::string> v;
        const std::string all = OIIO::get_string_attribute("extension_list");
        size_t i = 0;
        while (i < all.size()) {
            size_t end = all.find(';', i);
            if (end == std::string::npos) end = all.size();
            const std::string entry = all.substr(i, end - i);
            const size_t colon = entry.find(':');
            std::string exts = colon == std::string::npos ? entry : entry.substr(colon + 1);
            size_t k = 0;
            while (k <= exts.size()) {
                size_t c = exts.find(',', k);
                if (c == std::string::npos) c = exts.size();
                std::string e = exts.substr(k, c - k);
                std::transform(e.begin(), e.end(), e.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
                if (!e.empty() && std::find(v.begin(), v.end(), e) == v.end()) v.push_back(e);
                k = c + 1;
            }
            i = end + 1;
        }
        return v;
    }();
    return list;
}

bool canRead(const std::string& path) {
    std::string e = std::filesystem::path(path).extension().string();
    if (e.size() < 2) return false;
    e = e.substr(1);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    const auto& v = extensions();
    return std::find(v.begin(), v.end(), e) != v.end();
}

raster::Raster read(const std::string& path) {
    OIIO::ImageSpec config;
    config.attribute("oiio:UnassociatedAlpha", 1);  // keep straight alpha straight (Read premultiplies)
    auto in = OIIO::ImageInput::open(path, &config);
    if (!in) throw RenderError("cannot read " + path + ": " + OIIO::geterror());
    const OIIO::ImageSpec& spec = in->spec();
    const int w = spec.width, h = spec.height, nc = spec.nchannels;
    if (w <= 0 || h <= 0 || nc <= 0) throw RenderError("cannot read " + path + ": empty image");
    // up to RGBA: grey, grey + alpha, RGB, RGBA (extra channels are left out)
    const int alpha = spec.alpha_channel;
    std::vector<int> pick;
    if (nc == 1) pick = {0};
    else if (nc == 2) pick = {0, 1};
    else {
        pick = {0, 1, 2};
        if (alpha >= 3 || (alpha < 0 && nc >= 4)) pick.push_back(alpha >= 3 ? alpha : 3);
    }
    std::vector<float> all((size_t)w * h * nc);
    if (!in->read_image(0, 0, 0, nc, OIIO::TypeDesc::FLOAT, all.data()))
        throw RenderError("cannot read " + path + ": " + in->geterror());
    const bool straight = in->spec().get_int_attribute("oiio:UnassociatedAlpha", 0) != 0;
    in->close();
    raster::Raster r;
    r.w = w;
    r.h = h;
    r.n = (int)pick.size();
    r.isFloat = spec.format.is_floating_point();
    r.bits = spec.get_int_attribute("oiio:BitsPerSample", (int)spec.format.size() * 8);
    r.px.resize((size_t)w * h * r.n);
    const bool hasAlpha = r.n == 2 || r.n == 4;
    for (size_t p = 0; p < (size_t)w * h; ++p) {
        const float* s = &all[p * nc];
        float* d = &r.px[p * r.n];
        for (int c = 0; c < r.n; ++c) d[c] = s[pick[c]];
        if (hasAlpha && !straight) {  // OIIO hands back associated alpha: un-premultiply
            const float a = d[r.n - 1];
            if (a > 0)
                for (int c = 0; c < r.n - 1; ++c) d[c] /= a;
        }
    }
    return r;
}

std::string version() { return OIIO_VERSION_STRING; }

#endif

}  // namespace strata::oiio
