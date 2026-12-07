// welder stress: a repeatable stability test for heavy comps and huge EXRs.
//
// It makes (or reads) a sequence of large multi-layer EXR plates, builds a deep comp over them
// (each AOV layer shuffled out, graded and merged back, with blur, defocus-like blurs, transforms
// with motion blur and glows on top), then:
//   1. renders every frame to a Write node at full quality,
//   2. drives it the way an artist drives the viewer: random frames, proxy scales and regions,
//      with a knob edited before most renders (so caches are invalidated as they are in the editor),
//   3. repeats for as long as asked, watching memory between passes,
//   4. renders one frame again at the end and checks it is identical to the first time.
// Every failure is caught and counted instead of stopping the run. The report says what failed,
// how long frames took and whether memory kept growing. Exit code 0: passed, 1: something failed.
//
// The comp is also saved as stress.weld so the same heavy setup can be opened in the editor.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../core/Comp.h"
#include "../core/Engine.h"
#include "../gpu/Gpu.h"
#include "../core/Platform.h"
#include "../io/ExrIO.h"
#include "../io/ImageIO.h"

#if defined(_WIN32)
#include <psapi.h>  // (K32GetProcessMemoryInfo lives in kernel32: nothing more to link)
#elif defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace strata::stress {

namespace fs = std::filesystem;

// Resident memory of this process now and at its peak (MB). 0 where the system doesn't say.
struct Memory { double now = 0, peak = 0; };
static Memory memory() {
    Memory m;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) {
        m.now = pmc.WorkingSetSize / 1048576.0;
        m.peak = pmc.PeakWorkingSetSize / 1048576.0;
    }
#elif defined(__linux__)
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("VmRSS:", 0) == 0) m.now = std::atof(line.c_str() + 6) / 1024.0;
        if (line.rfind("VmHWM:", 0) == 0) m.peak = std::atof(line.c_str() + 6) / 1024.0;
    }
#elif defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &n) == KERN_SUCCESS) {
        m.now = info.resident_size / 1048576.0;
        m.peak = info.resident_size_max / 1048576.0;
    }
#endif
    return m;
}

struct Options {
    int width = 4096, height = 2160;
    int layers = 6;        // AOV layers besides rgba and depth
    int frames = 10;
    int depth = 3;         // how many times the grade / merge block repeats
    double minutes = 0;    // keep going for this long (0: one pass of each phase)
    int viewerRenders = 60;  // per pass
    unsigned seed = 1;
    std::string dir;       // where plates, renders and the report go
    std::string plates;    // use these plates instead of making them (a #### sequence)
    bool keep = false;     // keep the generated plates and renders
    int threads = 0;
    long cacheMb = 0;
};

static void usage() {
    std::printf(
        "welder stress [options]   (stability test: big multi-layer EXRs through a heavy comp)\n"
        "  --size 4096x2160     plate size\n"
        "  --layers 6           AOV layers per plate (each RGB), besides rgba and depth.Z\n"
        "  --frames 10          frames to make and render\n"
        "  --depth 3            how many times the grade / merge / blur block repeats\n"
        "  --plates seq.####.exr  use your own plates instead (their layers are used as found)\n"
        "  --minutes 0          keep driving it for this long (0: one pass)\n"
        "  --viewer-renders 60  random viewer renders per pass\n"
        "  --dir <folder>       create a separate run folder here (default: your temp folder)\n"
        "  --keep               keep the generated plates and renders\n"
        "  --seed 1  -t threads  --cache-mb N\n");
}

static double secsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

static std::string framePath(const std::string& pattern, int f) {
    const auto at = pattern.rfind("####");
    if (at == std::string::npos) return pattern;
    char buf[16];
    std::snprintf(buf, sizeof buf, "%04d", f);
    return pattern.substr(0, at) + buf + pattern.substr(at + 4);
}

// One frame of a synthetic CG plate: smooth gradients, edges and grain in every layer, so the
// compressors and filters all have real work (flat colour would compress to nothing).
static void makePlate(const std::string& path, const Options& o, int frame, const std::vector<std::string>& aovs,
                      const std::string& compression) {
    ChannelSet chans = {"R", "G", "B", "A", "depth.Z"};
    for (auto& l : aovs)
        for (const char* c : {"R", "G", "B"}) chans.push_back(l + "." + c);
    Image img(Box(0, 0, o.width, o.height), chans);
    const int nch = img.nch();
    const int W = o.width, H = o.height;
    const double t = frame * 0.07;
    std::vector<std::thread> pool;
    const int nt = std::max(1u, std::thread::hardware_concurrency());
    for (int k = 0; k < nt; ++k)
        pool.emplace_back([&, k] {
            uint32_t s = 2654435761u * (uint32_t)(frame * 131 + k + 1);
            for (int y = k; y < H; y += nt) {
                float* row = img.row(y);
                for (int x = 0; x < W; ++x) {
                    s = s * 1664525u + 1013904223u;
                    const float grain = ((s >> 9) / 8388608.0f - 0.5f) * 0.02f;
                    const double u = (double)x / W, v = (double)y / H;
                    // a soft-edged object moving across frame, over a graded background
                    const double cx = 0.3 + 0.4 * std::sin(t), cy = 0.5 + 0.2 * std::cos(t * 1.3);
                    const double d = std::hypot((u - cx) * W / H, v - cy);
                    const float a = (float)std::clamp((0.22 - d) * 40.0, 0.0, 1.0);
                    float* p = row + (size_t)x * nch;
                    const float bg = (float)(0.05 + 0.15 * v);
                    p[0] = bg * 0.8f + a * 0.9f + grain;
                    p[1] = bg * 0.9f + a * 0.45f + grain;
                    p[2] = bg + a * 0.2f + grain;
                    p[3] = std::max(a, 0.0f);
                    p[4] = (float)(a > 0 ? 10 + d * 50 : 1000);
                    for (size_t l = 0; l < aovs.size(); ++l) {
                        const float w = (float)(0.5 + 0.5 * std::sin(u * (7 + l) + v * (3 + l) + t + l));
                        for (int c = 0; c < 3; ++c) p[5 + l * 3 + c] = (a * w * (0.3f + 0.2f * c) + grain) / (float)(l + 1);
                    }
                }
            }
        });
    for (auto& th : pool) th.join();
    Format fmt;
    fmt.width = W;
    fmt.height = H;
    ExrWriteOptions eo;
    eo.type = ExrPixelType::Half;
    eo.compression = compression;
    writeExr(path, img, fmt, eo);
}

// The comp: Read -> for each AOV: Shuffle it to rgb, Grade, Merge (plus) onto the beauty ->
// `depth` blocks of ColorCorrect / Blur / Transform (motion blur) / Glow / Merge over a copy of
// itself -> Write. Every node is one artists use daily.
static json buildComp(const Options& o, const std::string& plates, const std::vector<std::string>& aovs, int first, int last,
                      const std::string& outPattern) {
    json nodes = json::array();
    auto add = [&](const std::string& name, const std::string& type, json inputs, json params) {
        nodes.push_back({{"name", name}, {"type", type}, {"inputs", inputs}, {"params", params}});
    };
    add("Plate", "Read", json::array(), {{"file", plates}, {"first", first}, {"last", last}});
    std::string beauty = "Plate";
    for (size_t l = 0; l < aovs.size(); ++l) {
        const std::string L = aovs[l], n = std::to_string(l);
        add("Shuffle_" + L, "Shuffle", {"Plate"},
            {{"mapping", json::array({json::array({"R", L + ".R"}), json::array({"G", L + ".G"}), json::array({"B", L + ".B"})})}});
        add("Grade_" + L, "Grade", {"Shuffle_" + L}, {{"multiply", {1.0 + 0.05 * l, 1.0, 1.0 - 0.03 * l, 1}}});
        add("Add_" + L, "Merge", {beauty, "Grade_" + L}, {{"operation", "plus"}, {"mix", 0.5}});
        beauty = "Add_" + L;
    }
    json tx = json::object();
    tx["keys"] = json::array({json::array({first, 0}), json::array({last, 40})});
    for (int d = 0; d < o.depth; ++d) {
        const std::string n = std::to_string(d);
        add("CC" + n, "ColorCorrect", {beauty}, {{"saturation", 1.1}, {"contrast", 1.05}});
        add("Blur" + n, "Blur", {"CC" + n}, {{"size", 6 + 4 * d}});
        add("Move" + n, "Transform", {"Blur" + n}, {{"translate", json::array({tx, 0})}, {"rotate", 2.5}, {"motionblur", 1}});
        add("Glow" + n, "Glow", {"Move" + n}, {{"tolerance", 0.6}, {"size", 20}});
        add("Over" + n, "Merge", {"CC" + n, "Glow" + n}, {{"operation", "over"}, {"mix", 0.7}});
        beauty = "Over" + n;
    }
    add("Out", "Write", {beauty}, {{"file", outPattern}, {"file_type", "exr"}, {"datatype", "half"}, {"compression", "zip"},
                                   {"channels", "rgba"}, {"create_directories", true}});
    return {{"strata", 1}, {"format", {{"width", o.width}, {"height", o.height}}}, {"frame_range", {first, last}}, {"nodes", nodes}};
}

// Knobs an artist might touch between renders: each edit changes the node's hash like a real edit.
struct Edit { std::string node, knob; double lo, hi; };

static double checksum(const Image& img) {
    double s = 0;
    for (size_t i = 0; i < img.data.size(); i += 7) s += (double)img.data[i] * (double)((i % 97) + 1);
    return s;
}

int run(int argc, char** argv, int start) {
    Options o;
    for (int i = start; i < argc; ++i) {
        std::string s = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + s);
            return argv[++i];
        };
        if (s == "--size") { if (std::sscanf(next().c_str(), "%dx%d", &o.width, &o.height) != 2) throw std::runtime_error("--size wants WxH"); }
        else if (s == "--layers") o.layers = std::stoi(next());
        else if (s == "--frames") o.frames = std::stoi(next());
        else if (s == "--depth") o.depth = std::stoi(next());
        else if (s == "--minutes") o.minutes = std::stod(next());
        else if (s == "--viewer-renders") o.viewerRenders = std::stoi(next());
        else if (s == "--seed") o.seed = (unsigned)std::stoul(next());
        else if (s == "--dir") o.dir = next();
        else if (s == "--plates") o.plates = next();
        else if (s == "--keep") o.keep = true;
        else if (s == "-t" || s == "--threads") o.threads = std::stoi(next());
        else if (s == "--cache-mb") o.cacheMb = std::stol(next());
        else if (s == "-h" || s == "--help") { usage(); return 0; }
        else { usage(); return 2; }
    }
    if (o.width < 16 || o.height < 16 || o.frames < 1 || o.layers < 0 || o.depth < 1) { usage(); return 2; }
    const fs::path parent = o.dir.empty() ? fs::temp_directory_path() : fs::absolute(o.dir);
    fs::create_directories(parent);
    const std::string prefix = "welder-stress-" + std::to_string(o.seed) + "-";
    fs::path dir;
    for (unsigned run = 1; ; ++run) {
        dir = parent / (prefix + std::to_string(run));
        if (fs::create_directory(dir)) break;
    }
    std::ostringstream report;
    auto say = [&](const char* fmt, auto... args) {
        char buf[1024];
        if constexpr (sizeof...(args) == 0) std::snprintf(buf, sizeof buf, "%s", fmt);
        else std::snprintf(buf, sizeof buf, fmt, args...);
        std::fputs(buf, stdout);
        std::fflush(stdout);
        report << buf;
    };
    auto sayLine = [&](const std::string& line) { say("%s\n", line.c_str()); };

    say("welder stress %s  -  %s\n", STRATA_VERSION, gpu::status().c_str());
    say("%.1f GB RAM, %u threads, folder %s\n", platform::physicalRamGB(), std::thread::hardware_concurrency(), dir.string().c_str());

    // ---- plates
    std::vector<std::string> aovs;
    std::string plates = o.plates.empty() ? "" : fs::absolute(o.plates).string();
    int first = 1001, last = 1001 + o.frames - 1;
    const auto memStart = memory();
    if (plates.empty()) {
        static const char* names[] = {"diffuse", "specular", "reflection", "refraction", "sss", "emission", "coat",
                                      "transmission", "indirect", "volume", "albedo", "shadow"};
        for (int l = 0; l < o.layers; ++l)
            aovs.push_back(l < 12 ? names[l] : "aov" + std::to_string(l));
        const int ch = 5 + 3 * o.layers;
        say("making %d plates: %dx%d, %d channels (rgba, depth.Z, %d AOV layers), half, about %.0f MB each uncompressed\n",
            o.frames, o.width, o.height, ch, o.layers, (double)o.width * o.height * ch * 2 / 1048576.0);
        plates = (dir / "plates" / "stress_plate.####.exr").string();
        fs::create_directories(dir / "plates");
        const char* comps[] = {"dwaa", "piz", "zip", "zips", "dwab", "pxr24"};  // every common compressor gets read
        auto t0 = std::chrono::steady_clock::now();
        for (int f = first; f <= last; ++f) makePlate(framePath(plates, f), o, f, aovs, comps[(f - first) % 6]);
        say("  made in %.1f s\n", secsSince(t0));
    } else {
        // the layers of the user's plates, as the first frame has them
        const auto hdr = readExrHeader(framePath(plates, first));
        for (auto& c : hdr.channels) {
            const auto dot = c.rfind('.');
            if (dot == std::string::npos) continue;
            const std::string layer = c.substr(0, dot);
            if (layer == "depth" || layer == "rgba") continue;
            if (std::find(aovs.begin(), aovs.end(), layer) == aovs.end() && c.substr(dot + 1) == "R") aovs.push_back(layer);
        }
        o.width = hdr.format.width;
        o.height = hdr.format.height;
        say("using %s: %dx%d, %zu channels, %zu RGB layers\n", plates.c_str(), o.width, o.height, hdr.channels.size(), aovs.size());
    }

    // ---- comp
    const std::string outPattern = (dir / "renders" / "stress_out.####.exr").string();
    // Frame tokens belong to the file name. Keep the run's parent path out of generated knob
    // values so that '#' in a workstation's temporary directory stays literal.
    const std::string compPlates = o.plates.empty() ? fs::path(plates).lexically_relative(dir).generic_string() : plates;
    json j = buildComp(o, compPlates, aovs, first, last, fs::path(outPattern).lexically_relative(dir).generic_string());
    {
        std::ofstream f(dir / "stress.weld");
        f << j.dump(2);
    }
    auto comp = Comp::fromJson(j, dir);
    for (auto& w : comp->warnings) say("warning: %s\n", w.c_str());
    say("comp: %zu nodes (saved as %s, open it in the editor to try the same setup there)\n", comp->nodes.size(),
        (dir / "stress.weld").string().c_str());

    EngineOptions eo;
    eo.threads = o.threads;
    eo.finalRender = true;
    eo.cacheBytes = (size_t)(o.cacheMb > 0 ? std::max(16L, o.cacheMb) : platform::renderCacheMB()) << 20;
    Engine engine(eo);
    Node* out = comp->find("Out");
    Node* view = out->inputs.empty() ? out : out->inputs[0];

    std::vector<Edit> edits;
    for (size_t l = 0; l < aovs.size(); ++l) edits.push_back({"Grade_" + aovs[l], "mix", 0.4, 1.0});
    for (int d = 0; d < o.depth; ++d) {
        const std::string n = std::to_string(d);
        edits.push_back({"CC" + n, "saturation", 0.6, 1.6});
        edits.push_back({"Blur" + n, "size", 0, 40});
        edits.push_back({"Move" + n, "rotate", -10, 10});
        edits.push_back({"Glow" + n, "size", 5, 60});
        edits.push_back({"Over" + n, "mix", 0.2, 1.0});
    }

    int failures = 0;
    std::vector<std::string> failureLines;
    auto fail = [&](const std::string& what, const std::string& why) {
        ++failures;
        if (failureLines.size() < 50) failureLines.push_back(what + ": " + why);
        say("  FAILED %s: %s\n", what.c_str(), why.c_str());
    };
    // Render with the same out-of-memory fallback a final render uses; anything else is a failure.
    auto guarded = [&](const std::string& what, auto fn) -> bool {
        try {
            try {
                fn();
            } catch (const std::bad_alloc&) {
                say("  %s: ran short of memory - freeing the caches and trying again\n", what.c_str());
                const size_t now = engine.cacheStats().budget;
                engine.cache().clear();
                engine.clearAssembled();
                engine.setCacheBudget(std::max(size_t(512) << 20, now / 2));
                fn();
            }
            return true;
        } catch (const std::exception& e) {
            fail(what, e.what());
        } catch (...) {
            fail(what, "unknown error");
        }
        return false;
    };

    // reference for the repeatability check: the middle frame, rendered before anything is edited
    const int midFrame = (first + last) / 2;
    double refSum = 0;
    guarded("reference render", [&] {
        auto img = engine.renderRegion(view, midFrame, view->format(engine, midFrame).box());
        refSum = checksum(*img);
    });

    std::mt19937 rng(o.seed);
    auto uni = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    std::vector<double> passMem;
    std::vector<double> frameTimes, viewerTimes;
    const auto tStart = std::chrono::steady_clock::now();
    int pass = 0;
    do {
        ++pass;
        say("\npass %d\n", pass);
        // 1. final render of every frame
        auto t0 = std::chrono::steady_clock::now();
        try { out->beginExecute(engine, first, last); } catch (const std::exception& e) { fail("start Write", e.what()); }
        for (int f = first; f <= last; ++f) {
            auto tf = std::chrono::steady_clock::now();
            if (guarded("final render frame " + std::to_string(f), [&] { out->execute(engine, f); }))
                frameTimes.push_back(secsSince(tf));
        }
        try { out->finishExecute(true); } catch (const std::exception& e) { fail("finish Write", e.what()); }
        const auto m1 = memory();
        say("  final render: %d frames in %.1f s; memory %.0f MB (peak %.0f MB)\n", last - first + 1, secsSince(t0), m1.now, m1.peak);
        for (int f = first; f <= last; ++f)
            if (!fs::exists(framePath(outPattern, f))) fail("final render frame " + std::to_string(f), "no file was written");

        // 2. viewer-style renders with edits
        t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < o.viewerRenders; ++i) {
            const int f = first + (int)(rng() % (unsigned)(last - first + 1));
            const double scales[] = {1.0, 0.5, 0.25, 0.125};
            const double sc = scales[rng() % 4];
            engine.setScale(sc);
            if (!edits.empty() && rng() % 4 != 0) {
                const Edit& e = edits[rng() % edits.size()];
                if (Node* n = comp->find(e.node)) {
                    n->params.data[e.knob] = uni(e.lo, e.hi);
                    n->paramsChanged();
                }
            }
            engine.clearMemo();
            const Format fmt = scaledFormat(view->format(engine, f), sc);
            // a region like the viewer's: the whole frame, or a zoomed-in part of it
            Box box = fmt.box();
            if (rng() % 2) {
                const int w = std::max(16, (int)(fmt.width * uni(0.1, 0.6))), h = std::max(16, (int)(fmt.height * uni(0.1, 0.6)));
                const int x = (int)uni(0, std::max(1, fmt.width - w)), y = (int)uni(0, std::max(1, fmt.height - h));
                box = Box(x, y, x + w, y + h);
            }
            auto tv = std::chrono::steady_clock::now();
            char what[96];
            std::snprintf(what, sizeof what, "viewer render %d (frame %d, scale %g)", i + 1, f, sc);
            if (guarded(what, [&] { engine.renderRegion(view, f, box); })) viewerTimes.push_back(secsSince(tv));
        }
        engine.setScale(1.0);
        const auto m2 = memory();
        passMem.push_back(m2.now);
        say("  viewer: %d renders in %.1f s; memory %.0f MB (peak %.0f MB)\n", o.viewerRenders, secsSince(t0), m2.now, m2.peak);
    } while (o.minutes > 0 && secsSince(tStart) < o.minutes * 60);

    // ---- repeatability: undo every edit (back to the comp as built) and render the reference again
    {
        auto fresh = Comp::fromJson(j, dir);
        Node* v2 = fresh->find("Out");
        v2 = v2->inputs.empty() ? v2 : v2->inputs[0];
        engine.clearMemo();
        double again = 0;
        if (guarded("repeat reference render", [&] { again = checksum(*engine.renderRegion(v2, midFrame, v2->format(engine, midFrame).box())); })) {
            const bool same = std::fabs(again - refSum) <= 1e-9 * std::max(1.0, std::fabs(refSum));
            say("\nrepeatability: frame %d rendered again after %d passes is %s\n", midFrame, pass, same ? "identical" : "DIFFERENT");
            if (!same) fail("repeatability", "the same frame rendered differently the second time");
        }
    }

    // ---- summary
    auto stats = [](std::vector<double> v) {
        if (v.empty()) return std::string("-");
        std::sort(v.begin(), v.end());
        char buf[96];
        std::snprintf(buf, sizeof buf, "median %.2f s, slowest %.2f s", v[v.size() / 2], v.back());
        return std::string(buf);
    };
    const auto mEnd = memory();
    say("\nframes: final %s; viewer %s\n", stats(frameTimes).c_str(), stats(viewerTimes).c_str());
    say("memory: %.0f MB at start, %.0f MB at end, peak %.0f MB (tile cache budget %.0f MB)\n", memStart.now, mEnd.now, mEnd.peak,
        engine.cacheStats().budget / 1048576.0);
    // Leak check: over the second half of the passes (the tile cache has filled by then), memory
    // should level off. Growth past a quarter of the cache budget or 512 MB means it isn't coming back.
    const double budgetMb = engine.cacheStats().budget / 1048576.0;
    say("memory outside the tile cache at the end: about %.0f MB\n", std::max(0.0, mEnd.now - std::min(budgetMb, engine.cacheStats().bytes / 1048576.0)));
    if (passMem.size() >= 4) {
        const size_t mid = passMem.size() / 2;
        const double grow = passMem.back() - passMem[mid];
        const double allow = std::max(512.0, budgetMb / 4);
        say("memory growth from pass %zu to pass %zu: %+.0f MB (allowed %.0f MB)\n", mid + 1, passMem.size(), grow, allow);
        if (grow > allow) fail("memory", "kept growing after the caches filled (a leak, or a cache that isn't bounded)");
    } else {
        say("(run with --minutes so there are 4 or more passes to check memory growth)\n");
    }
    if (failures) {
        say("\nRESULT: FAILED (%d problem%s)\n", failures, failures == 1 ? "" : "s");
        for (auto& l : failureLines) sayLine("  " + l);
    } else {
        say("\nRESULT: PASSED\n");
    }
    {
        std::ofstream f(dir / "stress-report.txt");
        f << report.str();
    }
    std::printf("report: %s\n", (dir / "stress-report.txt").string().c_str());
    if (!o.keep && o.plates.empty()) {
        std::error_code ec;
        for (int f = first; f <= last; ++f) {
            fs::remove(framePath(plates, f), ec);
            fs::remove(framePath(outPattern, f), ec);
        }
        fs::remove(dir / "plates", ec);
        fs::remove(dir / "renders", ec);
    }
    return failures ? 1 : 0;
}

}  // namespace strata::stress
