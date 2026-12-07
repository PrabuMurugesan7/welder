#include "Compare.h"

#include <cmath>
#include <cstdio>
#include <regex>

#include "ImageIO.h"

namespace strata::compare {

json Result::toJson() const {
    json j;
    j["pass"] = pass;
    if (!problem.empty()) j["problem"] = problem;
    j["width"] = width;
    j["height"] = height;
    j["max_error"] = maxError;
    j["over_tolerance_pixels"] = overTolerance;
    j["over_tolerance_percent"] = overPercent;
    j["worst"] = {{"x", worstX}, {"y", worstY}, {"channel", worstChannel}};
    json ch = json::object();
    for (const auto& [name, s] : channels)
        ch[name] = {{"max", s.maxError}, {"mean", s.meanError}, {"rmse", s.rmse}, {"psnr", s.psnr}};
    j["channels"] = ch;
    if (!missing.empty()) j["missing_channels"] = missing;
    return j;
}

Result images(const ExrFile& test, const ExrFile& reference, const Options& o, const std::string& diffPath) {
    Result r;
    if (!test.image || !reference.image) {
        r.problem = "no image";
        return r;
    }
    const Image& a = *test.image;
    const Image& b = *reference.image;
    if (test.format.width != reference.format.width || test.format.height != reference.format.height) {
        char t[96];
        std::snprintf(t, sizeof t, "format %dx%d vs reference %dx%d", test.format.width, test.format.height,
                      reference.format.width, reference.format.height);
        r.problem = t;
    }
    // which channels
    std::vector<std::string> names;
    if (!o.channels.empty()) {
        for (const auto& c : o.channels) {
            if (a.ch(c) >= 0 && b.ch(c) >= 0) names.push_back(c);
            else r.missing.push_back(c);
        }
    } else {
        for (const auto& c : b.channels) {
            if (a.ch(c) >= 0) names.push_back(c);
            else r.missing.push_back(c);
        }
        for (const auto& c : a.channels)
            if (b.ch(c) < 0) r.missing.push_back(c);
    }
    if (names.empty()) {
        if (r.problem.empty()) r.problem = "no channels in common";
        return r;
    }
    if (!r.missing.empty() && r.problem.empty()) {
        r.problem = "channels not in both:";
        for (const auto& m : r.missing) r.problem += " " + m;
    }
    const Box box = a.bounds.unite(b.bounds).unite(reference.format.box());
    r.width = box.width();
    r.height = box.height();
    const int n = (int)names.size();
    std::vector<int> ia(n), ib(n);
    for (int c = 0; c < n; ++c) {
        ia[c] = a.ch(names[c]);
        ib[c] = b.ch(names[c]);
    }
    std::vector<double> sum(n, 0), sum2(n, 0), mx(n, 0);
    Image diff;
    if (!diffPath.empty()) diff = Image(box, ChannelSet(names.begin(), names.end()));
    for (int y = box.y1; y < box.y2; ++y)
        for (int x = box.x1; x < box.x2; ++x) {
            bool over = false;
            float* d = diffPath.empty() ? nullptr : diff.px(x, y);
            for (int c = 0; c < n; ++c) {
                const float va = a.at(x, y, ia[c]), vb = b.at(x, y, ib[c]);
                // NaN / inf on one side only is as different as can be; on both, the same
                double e;
                if (std::isfinite(va) && std::isfinite(vb)) e = std::fabs((double)va - vb);
                else e = (std::isnan(va) && std::isnan(vb)) || va == vb ? 0.0 : 1e30;
                sum[c] += std::min(e, 1e6);
                sum2[c] += std::min(e, 1e6) * std::min(e, 1e6);
                if (e > mx[c]) mx[c] = e;
                if (e > r.maxError) {
                    r.maxError = e;
                    r.worstX = x;
                    r.worstY = y;
                    r.worstChannel = names[c];
                }
                if (e > o.tolerance) over = true;
                if (d) d[c] = (float)std::min(e, 1e30);
            }
            if (over) ++r.overTolerance;
        }
    const double count = std::max<double>(1, (double)box.area());
    for (int c = 0; c < n; ++c) {
        ChannelStats s;
        s.maxError = mx[c];
        s.meanError = sum[c] / count;
        s.rmse = std::sqrt(sum2[c] / count);
        s.psnr = s.rmse > 0 ? std::min(999.0, 20 * std::log10(1.0 / s.rmse)) : 999.0;
        r.channels[names[c]] = s;
    }
    r.overPercent = 100.0 * (double)r.overTolerance / count;
    r.pass = r.problem.empty() && r.overPercent <= o.failPercent + 1e-12;
    if (!diffPath.empty()) {
        WriteOptions w;
        w.exrType = ExrPixelType::Float;
        w.raw = true;
        writeImage(diffPath, diff, reference.format, w);
    }
    return r;
}

std::string framePath(const std::string& pattern, long frame) {
    std::string s = pattern;
    // ####, %04d, $F4 / $F
    static const std::regex hashes("#+"), printfStyle("%0?([0-9]*)d"), houdini("\\$F([0-9]*)");
    std::smatch m;
    auto pad = [&](int width) {
        char b[32];
        std::snprintf(b, sizeof b, "%0*ld", std::max(1, width), frame);
        return std::string(b);
    };
    if (std::regex_search(s, m, hashes)) return m.prefix().str() + pad((int)m.length()) + m.suffix().str();
    if (std::regex_search(s, m, printfStyle))
        return m.prefix().str() + pad(m[1].length() ? std::stoi(m[1].str()) : 1) + m.suffix().str();
    if (std::regex_search(s, m, houdini))
        return m.prefix().str() + pad(m[1].length() ? std::stoi(m[1].str()) : 1) + m.suffix().str();
    return s;
}

}  // namespace strata::compare
