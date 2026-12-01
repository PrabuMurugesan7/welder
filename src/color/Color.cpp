#include "../core/Parallel.h"
#include "Color.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>

#include "../core/Comp.h"

#ifdef STRATA_HAVE_OCIO
#include <OpenColorIO/OpenColorIO.h>
namespace OCIO = OCIO_NAMESPACE;
#endif

namespace strata::color {

std::string configOf(const Comp* c) {
    if (!c || c->project.ocioConfig.empty()) return kDefaultConfig;
    const auto& path = c->project.ocioConfig;
    return path.starts_with("ocio://") ? path : c->resolvePath(path);
}
std::string workingOf(const Comp* c) {
    return c && !c->project.workingSpace.empty() ? c->project.workingSpace : std::string(kLinearRec709);
}
std::string defaultIntegerSpace(const Comp* c) {
    return c && !c->project.integerSpace.empty() ? c->project.integerSpace : std::string(kSrgbTexture);
}

void matchProjectSpaces(Comp& comp) {
    const auto config = configOf(&comp);
    if (!haveOCIO() || !configError(config).empty()) return;
    auto& p = comp.project;
    if (canonical(config, p.workingSpace).empty()) {
        const auto linear = canonical(config, "scene_linear");
        if (!linear.empty()) p.workingSpace = linear;
    }
    if (canonical(config, p.integerSpace).empty()) {
        for (const char* role : {kSrgbTexture, "texture_paint", "color_picking", "scene_linear"}) {
            const auto space = canonical(config, role);
            if (!space.empty()) { p.integerSpace = space; break; }
        }
    }
    const auto available = displays(config);
    if (std::find(available.begin(), available.end(), p.viewerDisplay) == available.end()) p.viewerDisplay.clear();
    const auto choices = views(config, p.viewerDisplay.empty() ? defaultDisplay(config) : p.viewerDisplay);
    if (std::find(choices.begin(), choices.end(), p.viewerView) == choices.end()) p.viewerView.clear();
}

namespace {

std::mutex gM;

float srgbDecode(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float srgbEncode(float v) {
    if (v <= 0.0031308f) return v * 12.92f;
    return 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

class FnTransform : public Transform {
public:
    explicit FnTransform(float (*f)(float)) : f_(f) {}
    void apply(float* rgb, long n, int stride) const override {
        if (!f_) return;
        for (long i = 0; i < n; ++i)
            for (int k = 0; k < 3; ++k) rgb[i * stride + k] = f_(rgb[i * stride + k]);
    }

private:
    float (*f_)(float);
};

TransformPtr identityT() {
    static auto t = [] {
        auto p = std::make_shared<FnTransform>(nullptr);
        p->identity = true;
        return p;
    }();
    return t;
}

// Built-in names (and the usual aliases) for the fallback without OCIO.
int builtinKind(const std::string& s) {  // 0 linear, 1 sRGB, 2 raw, -1 unknown
    static const std::map<std::string, int> m = {
        {kLinearRec709, 0}, {"lin_rec709", 0}, {"lin_srgb", 0}, {"scene_linear", 0}, {"linear", 0},
        {"Linear Rec.709", 0}, {kSrgbTexture, 1}, {"srgb_texture", 1}, {"sRGB", 1}, {"sRGB - Texture", 1},
        {"Gamma1.8",10},{"Gamma2.2",11},{"Gamma2.4",12},{"Gamma2.6",13},{"Gamma2.8",14},{"rec709",4},{"Cineon",5},{"ACES2065-1",3},{"lin_ap0",3},{"color_picking", 1}, {"texture_paint", 1}, {"srgb_tx", 1}, {"Raw", 2}, {"raw", 2}, {"data", 2}, {"none", 2}};
    auto it = m.find(s);
    return it == m.end() ? -1 : it->second;
}

class BuiltinTransform final:public Transform {
    int source_,dest_;
    static float decode(float v,int k){if(k==1)return srgbDecode(v);if(k>=10)return std::copysign(std::pow(std::fabs(v),k==10?1.8f:k==11?2.2f:k==12?2.4f:k==14?2.8f:2.6f),v);if(k==4)return v<.081f?v/4.5f:std::pow((v+.099f)/1.099f,1/.45f);if(k==5){const double black=std::pow(10.,(95.-685)*.002/.6);return (float)((std::pow(10.,(v*1023-685)*.002/.6)-black)/(1-black));}return v;}
    static float encode(float v,int k){if(k==1)return srgbEncode(v);if(k>=10)return std::copysign(std::pow(std::fabs(v),1/(k==10?1.8f:k==11?2.2f:k==12?2.4f:k==14?2.8f:2.6f)),v);if(k==4)return v<.018f?4.5f*v:1.099f*std::pow(v,.45f)-.099f;if(k==5){const double black=std::pow(10.,(95.-685)*.002/.6);return (float)((std::log10(std::max(1e-20,(double)v*(1-black)+black))*.6/.002+685)/1023);}return v;}
public:
    BuiltinTransform(int s,int d):source_(s),dest_(d){}
    void apply(float* rgb,long n,int stride)const override{
        static const float toAp0[9]={0.439632981919f,0.382988698152f,0.177378319929f,0.0897764429588f,0.813439428749f,0.0967841282922f,0.0175411703832f,0.111546553302f,0.870912276314f},fromAp0[9]={2.52168618674f,-1.13413098824f,-0.387555198504f,-0.27647991423f,1.37271908767f,-0.0962391734383f,-0.015378064966f,-0.152975335867f,1.16835340083f};
        for(long i=0;i<n;++i){float v[3];for(int c=0;c<3;++c)v[c]=decode(rgb[i*stride+c],source_);
            if(source_==3 || dest_==3){const float* m=source_==3?fromAp0:toAp0;float r[3];for(int c=0;c<3;++c)r[c]=m[c*3]*v[0]+m[c*3+1]*v[1]+m[c*3+2]*v[2];std::copy(r,r+3,v);}
            for(int c=0;c<3;++c)rgb[i*stride+c]=encode(v[c],dest_);
        }
    }
};

#ifdef STRATA_HAVE_OCIO
std::map<std::string, std::pair<OCIO::ConstConfigRcPtr, std::string>>& configs() {
    static std::map<std::string, std::pair<OCIO::ConstConfigRcPtr, std::string>> m;
    return m;
}

// Loaded configs, by path / URI (errors remembered too).
OCIO::ConstConfigRcPtr cfg(const std::string& path, std::string* err) {
    std::lock_guard<std::mutex> l(gM);
    auto& m = configs();
    auto it = m.find(path);
    if (it == m.end()) {
        OCIO::ConstConfigRcPtr c;
        std::string e;
        try {
            c = OCIO::Config::CreateFromFile(path.c_str());
        } catch (std::exception& ex) {
            e = ex.what();
        }
        it = m.emplace(path, std::make_pair(c, e)).first;
    }
    if (!it->second.first && err) *err = "OCIO config " + path + ": " + it->second.second;
    return it->second.first;
}

class OcioTransform : public Transform {
public:
    explicit OcioTransform(OCIO::ConstCPUProcessorRcPtr p) : p_(std::move(p)) { identity = p_->isNoOp(); }
    void apply(float* rgb, long n, int stride) const override {
        if (identity || n <= 0) return;
        OCIO::PackedImageDesc d(rgb, n, 1, OCIO::CHANNEL_ORDERING_RGB, OCIO::BIT_DEPTH_F32, sizeof(float),
                                (ptrdiff_t)stride * sizeof(float), (ptrdiff_t)stride * sizeof(float) * n);
        p_->apply(d);
    }

private:
    OCIO::ConstCPUProcessorRcPtr p_;
};

std::map<std::string, TransformPtr>& tcache() {
    static std::map<std::string, TransformPtr> m;
    return m;
}

TransformPtr cached(const std::string& key, const std::function<OCIO::ConstProcessorRcPtr()>& make, std::string* err) {
    {
        std::lock_guard<std::mutex> l(gM);
        auto it = tcache().find(key);
        if (it != tcache().end()) return it->second;
    }
    TransformPtr t;
    try {
        auto proc = make();
        if (!proc) return nullptr;
        t = std::make_shared<OcioTransform>(proc->getOptimizedCPUProcessor(OCIO::OPTIMIZATION_DEFAULT));
    } catch (std::exception& e) {
        if (err) *err = e.what();
        return nullptr;
    }
    std::lock_guard<std::mutex> l(gM);
    if (tcache().size() > 256) tcache().clear();
    tcache()[key] = t;
    return t;
}

OCIO::Interpolation interp(const std::string& s) {
    if (s == "nearest") return OCIO::INTERP_NEAREST;
    if (s == "tetrahedral") return OCIO::INTERP_TETRAHEDRAL;
    if (s == "cubic") return OCIO::INTERP_CUBIC;
    if (s == "best") return OCIO::INTERP_BEST;
    return OCIO::INTERP_LINEAR;
}
#endif

}  // namespace

bool haveOCIO() {
#ifdef STRATA_HAVE_OCIO
    return true;
#else
    return false;
#endif
}

std::string configError(const std::string& config) {
#ifdef STRATA_HAVE_OCIO
    std::string err;
    return cfg(config.empty() ? kDefaultConfig : config, &err) ? "" : err;
#else
    (void)config;
    return "built without OpenColorIO";
#endif
}

std::string reloadConfig(const std::string& config) {
#ifdef STRATA_HAVE_OCIO
    {
        std::lock_guard<std::mutex> lock(gM);
        OCIO::ClearAllCaches();
        configs().erase(config.empty() ? kDefaultConfig : config);
        tcache().clear();
    }
#endif
    return configError(config);
}

std::vector<SpaceInfo> spaces(const std::string& config) {
    std::vector<SpaceInfo> v;
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr)) {
        for (int i = 0; i < c->getNumColorSpaces(); ++i) {
            auto cs = c->getColorSpace(c->getColorSpaceNameByIndex(i));
            if (!cs) continue;
            SpaceInfo s{cs->getName(), cs->getFamily(), cs->getDescription(), {}};
            for (size_t a = 0; a < cs->getNumAliases(); ++a) s.aliases.push_back(cs->getAlias(a));
            v.push_back(std::move(s));
        }
        return v;
    }
#else
    (void)config;
#endif
    v.push_back({kLinearRec709, "Utility", "", {"lin_rec709"}});
    v.push_back({kSrgbTexture, "Utility", "", {"srgb_texture"}});
    v.push_back({"Raw", "Utility", "", {}});
    return v;
}

std::vector<std::string> displays(const std::string& config) {
    std::vector<std::string> v;
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr))
        for (int i = 0; i < c->getNumDisplays(); ++i) v.push_back(c->getDisplay(i));
#else
    (void)config;
    v.push_back("sRGB - Display");
#endif
    return v;
}

std::vector<std::string> views(const std::string& config, const std::string& d) {
    std::vector<std::string> v;
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr))
        for (int i = 0; i < c->getNumViews(d.c_str()); ++i) v.push_back(c->getView(d.c_str(), i));
#else
    (void)config;
    (void)d;
    v.push_back("Un-tone-mapped");
#endif
    return v;
}

std::vector<std::string> looks(const std::string& config) {
    std::vector<std::string> v;
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr))
        for (int i = 0; i < c->getNumLooks(); ++i) v.push_back(c->getLookNameByIndex(i));
#else
    (void)config;
#endif
    return v;
}

std::string defaultDisplay(const std::string& config) {
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr)) return c->getDefaultDisplay();
#else
    (void)config;
#endif
    return "sRGB - Display";
}

std::string defaultView(const std::string& config, const std::string& d) {
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr)) return c->getDefaultView(d.c_str());
#else
    (void)config;
    (void)d;
#endif
    return "Un-tone-mapped";
}

std::string canonical(const std::string& config, const std::string& space) {
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, nullptr)) {
        auto cs = c->getColorSpace(space.c_str());  // names, aliases and roles
        if (cs) return cs->getName();
        return builtinKind(space) >= 4 ? space : "";  // Welder's own transfer spaces (convert bridges them)
    }
#else
    (void)config;
#endif
    int k = builtinKind(space);
    return k==0?kLinearRec709:k==1?kSrgbTexture:k==2?"Raw":k==3?"ACES2065-1":k>=0?space:"";
}

// One transform after another (a built-in space bridged to a config's space).
class ChainTransform final : public Transform {
    TransformPtr a_, b_;
public:
    ChainTransform(TransformPtr a, TransformPtr b) : a_(std::move(a)), b_(std::move(b)) { identity = a_->identity && b_->identity; }
    void apply(float* rgb, long n, int stride) const override {
        if (!a_->identity) a_->apply(rgb, n, stride);
        if (!b_->identity) b_->apply(rgb, n, stride);
    }
};

TransformPtr convert(const std::string& config, const std::string& src, const std::string& dst, std::string* err) {
    if (src == dst) return identityT();
    const int builtinSource=builtinKind(src),builtinDest=builtinKind(dst);
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, err)) {
        // Welder's own transfer spaces (Cineon, Gamma1.8-2.8, rec709: the DPX / Cineon and integer
        // defaults) that this config doesn't define - the ACES configs have no "Cineon" - are bridged
        // through a scene-linear space the config does know.
        const bool srcMissing = builtinSource >= 4 && !c->getColorSpace(src.c_str());
        const bool dstMissing = builtinDest >= 4 && !c->getColorSpace(dst.c_str());
        if (srcMissing && dstMissing) return std::make_shared<BuiltinTransform>(builtinSource, builtinDest);
        if (srcMissing || dstMissing) {
            static const std::pair<const char*, int> pivots[] = {
                {"ACES2065-1", 3}, {kLinearRec709, 0}, {"lin_rec709", 0}, {"Linear Rec.709 (sRGB)", 0}};
            for (auto& [name, kind] : pivots) {
                if (!c->getColorSpace(name)) continue;
                TransformPtr a = srcMissing ? TransformPtr(std::make_shared<BuiltinTransform>(builtinSource, kind))
                                            : convert(config, src, name, err);
                TransformPtr b = dstMissing ? TransformPtr(std::make_shared<BuiltinTransform>(kind, builtinDest))
                                            : convert(config, name, dst, err);
                if (!a || !b) return nullptr;
                return std::make_shared<ChainTransform>(a, b);
            }
        }
        if (!c->getColorSpace(src.c_str())) {
            if (err) *err = "unknown colour space '" + src + "'";
            return nullptr;
        }
        if (!c->getColorSpace(dst.c_str())) {
            if (err) *err = "unknown colour space '" + dst + "'";
            return nullptr;
        }
        return cached("cs|" + config + "|" + c->getCacheID() + "|" + src + "|" + dst, [&] { return c->getProcessor(src.c_str(), dst.c_str()); },
                      err);
    }
#endif
    int a = builtinKind(src), b = builtinKind(dst);
    if (a < 0 || b < 0) {
        if (err) *err = "unknown colour space '" + (a < 0 ? src : dst) + "' (no OpenColorIO)";
        return nullptr;
    }
    if (a == b || a == 2 || b == 2) return identityT();
    return std::make_shared<BuiltinTransform>(a,b);
}

TransformPtr convertWithContext(const std::string& config,const std::string& src,const std::string& dst,const std::map<std::string,std::string>& vars,std::string* err){
#ifdef STRATA_HAVE_OCIO
    if(!vars.empty())if(auto c=cfg(config,err)){
        auto context=c->getCurrentContext()->createEditableCopy();std::string key="context|"+config+"|"+c->getCacheID()+"|"+src+"|"+dst;
        for(const auto& [k,v]:vars){context->setStringVar(k.c_str(),v.c_str());key+='|'+k+'='+v;}
        return cached(key,[&]{return c->getProcessor(context,src.c_str(),dst.c_str());},err);
    }
#else
    (void)vars;
#endif
    return convert(config,src,dst,err);
}

TransformPtr display(const std::string& config, const std::string& src, const std::string& d, const std::string& v,
                     bool inverse, std::string* err) {
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, err)) {
        return cached("dv|" + config + "|" + c->getCacheID() + "|" + src + "|" + d + "|" + v + (inverse ? "|inv" : ""),
                      [&] {
                          auto t = OCIO::DisplayViewTransform::Create();
                          t->setSrc(src.c_str());
                          t->setDisplay(d.c_str());
                          t->setView(v.c_str());
                          t->setDirection(inverse ? OCIO::TRANSFORM_DIR_INVERSE : OCIO::TRANSFORM_DIR_FORWARD);
                          return c->getProcessor(t);
                      },
                      err);
    }
    return nullptr;
#else
    (void)d;
    (void)v;
    return inverse ? convert(config, kSrgbTexture, src, err) : convert(config, src, kSrgbTexture, err);
#endif
}

TransformPtr look(const std::string& config, const std::string& src, const std::string& dst, const std::string& lk,
                  bool inverse, std::string* err) {
#ifdef STRATA_HAVE_OCIO
    if (auto c = cfg(config, err)) {
        return cached("lk|" + config + "|" + c->getCacheID() + "|" + src + "|" + dst + "|" + lk + (inverse ? "|inv" : ""),
                      [&] {
                          auto t = OCIO::LookTransform::Create();
                          t->setSrc(src.c_str());
                          t->setDst(dst.c_str());
                          t->setLooks(lk.c_str());
                          t->setDirection(inverse ? OCIO::TRANSFORM_DIR_INVERSE : OCIO::TRANSFORM_DIR_FORWARD);
                          return c->getProcessor(t);
                      },
                      err);
    }
    return nullptr;
#else
    (void)src;
    (void)dst;
    (void)lk;
    (void)inverse;
    if (err) *err = "built without OpenColorIO";
    return nullptr;
#endif
}

TransformPtr file(const std::string& path, const std::string& cccid, const std::string& interpolation, bool inverse,
                  std::string* err) {
#ifdef STRATA_HAVE_OCIO
    // file transforms don't need a particular config: use the built-in default
    if (auto c = cfg("ocio://default", err)) {
        return cached("ft|" + path + "|" + cccid + "|" + interpolation + (inverse ? "|inv" : ""),
                      [&] {
                          auto t = OCIO::FileTransform::Create();
                          t->setSrc(path.c_str());
                          if (!cccid.empty()) t->setCCCId(cccid.c_str());
                          t->setInterpolation(interp(interpolation));
                          t->setDirection(inverse ? OCIO::TRANSFORM_DIR_INVERSE : OCIO::TRANSFORM_DIR_FORWARD);
                          return c->getProcessor(t);
                      },
                      err);
    }
    return nullptr;
#else
    (void)path;
    (void)cccid;
    (void)interpolation;
    (void)inverse;
    if (err) *err = "built without OpenColorIO";
    return nullptr;
#endif
}

TransformPtr cdl(const double slope[3], const double offset[3], const double power[3], double saturation, bool inverse,
                 std::string* err) {
#ifdef STRATA_HAVE_OCIO
    char key[512];
    std::snprintf(key, sizeof(key), "cdl|%.9g %.9g %.9g|%.9g %.9g %.9g|%.9g %.9g %.9g|%.9g|%d", slope[0], slope[1],
                  slope[2], offset[0], offset[1], offset[2], power[0], power[1], power[2], saturation, (int)inverse);
    if (auto c = cfg("ocio://default", err)) {
        return cached(key,
                      [&] {
                          auto t = OCIO::CDLTransform::Create();
                          t->setSlope(slope);
                          t->setOffset(offset);
                          t->setPower(power);
                          t->setSat(saturation);
                          t->setDirection(inverse ? OCIO::TRANSFORM_DIR_INVERSE : OCIO::TRANSFORM_DIR_FORWARD);
                          return c->getProcessor(t);
                      },
                      err);
    }
    return nullptr;
#else
    (void)slope;
    (void)offset;
    (void)power;
    (void)saturation;
    (void)inverse;
    if (err) *err = "built without OpenColorIO";
    return nullptr;
#endif
}

void apply(const Transform& t, Image& img, bool unpremult) {
    if (t.identity) return;
    const int r = img.ch("R"), g = img.ch("G"), b = img.ch("B"), a = img.ch("A");
    if (r < 0 && g < 0 && b < 0) return;
    const long n = (long)img.bounds.area();
    const int nc = img.nch();
    float* d = img.data.data();
    const bool packed = r >= 0 && g == r + 1 && b == r + 2 && !(unpremult && a >= 0);
    if (packed) {
        // in place, in rows (keeps the work per call bounded)
        parallelFor(n, 1 << 15, [&](long i0, long i1) {  // CPU processors are thread-safe
            const long chunk = 1 << 16;
            for (long i = i0; i < i1; i += chunk) t.apply(d + i * nc + r, std::min(chunk, i1 - i), nc);
        });
        return;
    }
    std::vector<float> buf((size_t)n * 3);
    for (long i = 0; i < n; ++i) {
        const float* p = d + i * nc;
        float al = a >= 0 ? p[a] : 1.0f;
        float s = unpremult && a >= 0 && al > 0 ? 1.0f / al : 1.0f;
        buf[i * 3] = r >= 0 ? p[r] * s : 0;
        buf[i * 3 + 1] = g >= 0 ? p[g] * s : 0;
        buf[i * 3 + 2] = b >= 0 ? p[b] * s : 0;
    }
    t.apply(buf.data(), n, 3);
    for (long i = 0; i < n; ++i) {
        float* p = d + i * nc;
        float al = a >= 0 ? p[a] : 1.0f;
        float s = unpremult && a >= 0 ? (al > 0 ? al : 0.0f) : 1.0f;
        if (unpremult && a >= 0 && al <= 0) continue;  // nothing to colour
        if (r >= 0) p[r] = buf[i * 3] * s;
        if (g >= 0) p[g] = buf[i * 3 + 1] * s;
        if (b >= 0) p[b] = buf[i * 3 + 2] * s;
    }
}

std::shared_ptr<const GpuShader> gpuDisplay(const std::string& config, const std::string& src, const std::string& d,
                                            const std::string& v, std::string* err) {
#ifdef STRATA_HAVE_OCIO
    auto c = cfg(config, err);
    if (!c) return nullptr;
    std::string key = config + "|" + c->getCacheID() + "|" + src + "|" + d + "|" + v;
    static std::map<std::string, std::shared_ptr<const GpuShader>> cache;
    {
        std::lock_guard<std::mutex> l(gM);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    auto s = std::make_shared<GpuShader>();
    try {
        auto t = OCIO::DisplayViewTransform::Create();
        t->setSrc(src.c_str());
        t->setDisplay(d.c_str());
        t->setView(v.c_str());
        auto proc = c->getProcessor(t);
        auto gpu = proc->getOptimizedGPUProcessor(OCIO::OPTIMIZATION_DEFAULT);
        auto desc = OCIO::GpuShaderDesc::CreateShaderDesc();
        desc->setLanguage(OCIO::GPU_LANGUAGE_GLSL_4_0);
        desc->setFunctionName("OCIODisplay");
        desc->setResourcePrefix("ocio_");
        desc->setAllowTexture1D(false);
        gpu->extractGpuShaderInfo(desc);
        s->code = desc->getShaderText();
        for (unsigned i = 0; i < desc->getNum3DTextures(); ++i) {
            const char *tn = nullptr, *sn = nullptr;
            unsigned edge = 0;
            OCIO::Interpolation in = OCIO::INTERP_LINEAR;
            desc->get3DTexture(i, tn, sn, edge, in);
            const float* vals = nullptr;
            desc->get3DTextureValues(i, vals);
            GpuTexture g;
            g.textureName = tn;
            g.samplerName = sn;
            g.width = g.height = g.depth = (int)edge;
            g.channels = 3;
            g.linear = in != OCIO::INTERP_NEAREST;
            g.values.assign(vals, vals + (size_t)edge * edge * edge * 3);
            s->textures.push_back(std::move(g));
        }
        for (unsigned i = 0; i < desc->getNumTextures(); ++i) {
            const char *tn = nullptr, *sn = nullptr;
            unsigned w = 0, h = 0;
            OCIO::GpuShaderDesc::TextureType ch = OCIO::GpuShaderDesc::TEXTURE_RGB_CHANNEL;
            OCIO::GpuShaderDesc::TextureDimensions dims = OCIO::GpuShaderDesc::TEXTURE_2D;
            OCIO::Interpolation in = OCIO::INTERP_LINEAR;
            desc->getTexture(i, tn, sn, w, h, ch, dims, in);
            const float* vals = nullptr;
            desc->getTextureValues(i, vals);
            GpuTexture g;
            g.textureName = tn;
            g.samplerName = sn;
            g.width = (int)w;
            g.height = (int)std::max(1u, h);
            g.channels = ch == OCIO::GpuShaderDesc::TEXTURE_RED_CHANNEL ? 1 : 3;
            g.linear = in != OCIO::INTERP_NEAREST;
            g.values.assign(vals, vals + (size_t)g.width * g.height * g.channels);
            s->textures.push_back(std::move(g));
        }
        for (unsigned i = 0; i < desc->getNumUniforms(); ++i) {
            OCIO::GpuShaderDesc::UniformData ud;
            const char* name = desc->getUniform(i, ud);
            GpuUniform u;
            u.name = name;
            switch (ud.m_type) {
                case OCIO::UNIFORM_DOUBLE: u.type = 0; u.f = {(float)ud.m_getDouble()}; break;
                case OCIO::UNIFORM_BOOL: u.type = 1; u.i = {ud.m_getBool() ? 1 : 0}; break;
                case OCIO::UNIFORM_FLOAT3: {
                    auto f3 = ud.m_getFloat3();
                    u.type = 2;
                    u.f = {f3[0], f3[1], f3[2]};
                    break;
                }
                case OCIO::UNIFORM_VECTOR_FLOAT: {
                    u.type = 3;
                    int n = ud.m_vectorFloat.m_getSize();
                    const float* p = ud.m_vectorFloat.m_getVector();
                    u.f.assign(p, p + n);
                    break;
                }
                case OCIO::UNIFORM_VECTOR_INT: {
                    u.type = 4;
                    int n = ud.m_vectorInt.m_getSize();
                    const int* p = ud.m_vectorInt.m_getVector();
                    u.i.assign(p, p + n);
                    break;
                }
                default: continue;
            }
            s->uniforms.push_back(std::move(u));
        }
        s->key = key + "|" + proc->getCacheID();
    } catch (std::exception& e) {
        if (err) *err = e.what();
        return nullptr;
    }
    std::lock_guard<std::mutex> l(gM);
    cache[key] = s;
    return s;
#else
    (void)config;
    (void)src;
    (void)d;
    (void)v;
    if (err) *err = "built without OpenColorIO";
    return nullptr;
#endif
}

}  // namespace strata::color
