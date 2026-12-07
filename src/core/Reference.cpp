#include "Reference.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <set>
#ifdef _WIN32
#include <windows.h>
#endif


namespace strata::refs {

namespace fs = std::filesystem;

namespace {

// pattern "Despill_v###.sgizmo" -> prefix "Despill_v", digits 3, suffix ".sgizmo" (file name only)
struct Pattern {
    fs::path dir;
    std::string prefix, suffix;
    int digits = 0;  // 0: not versioned
};

Pattern parse(const std::string& pattern) {
    Pattern p;
    const fs::path path(pattern);
    p.dir = path.parent_path();
    const std::string name = path.filename().string();
    const auto at = name.find('#');
    if (at == std::string::npos) {
        p.prefix = name;
        return p;
    }
    auto end = at;
    while (end < name.size() && name[end] == '#') ++end;
    p.prefix = name.substr(0, at);
    p.suffix = name.substr(end);
    p.digits = (int)(end - at);
    return p;
}

std::string fileFor(const Pattern& p, int v) {
    std::string num = std::to_string(v);
    if ((int)num.size() < p.digits) num.insert(0, p.digits - num.size(), '0');
    return (p.dir / (p.prefix + num + p.suffix)).string();
}

std::string userName() {
    for (const char* k : {"USERNAME", "USER", "LOGNAME"})
        if (const char* v = std::getenv(k); v && *v) return v;
    return "";
}

std::string now() {
    std::time_t t = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buf;
}

fs::path u8(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }

std::string absoluteFor(const Comp& comp, const std::string& p) {
    return isAbsolutePath(p) ? p : comp.resolvePath(p);
}

}  // namespace

std::vector<int> versionsOnDisk(const std::string& pattern) {
    std::vector<int> out;
    const Pattern p = parse(pattern);
    if (!p.digits) return out;
    std::error_code ec;
    const fs::path dir = p.dir.empty() ? fs::path(".") : p.dir;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() <= p.prefix.size() + p.suffix.size()) continue;
        if (name.compare(0, p.prefix.size(), p.prefix) != 0) continue;
        if (name.compare(name.size() - p.suffix.size(), p.suffix.size(), p.suffix) != 0) continue;
        const std::string mid = name.substr(p.prefix.size(), name.size() - p.prefix.size() - p.suffix.size());
        if (mid.empty() || mid.size() > 9 || !std::all_of(mid.begin(), mid.end(), [](char c) { return c >= '0' && c <= '9'; })) continue;
        out.push_back(std::stoi(mid));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string resolveFile(const std::string& pattern, const std::string& version, int* resolvedVersion, std::string* err) {
    if (resolvedVersion) *resolvedVersion = 0;
    if (pattern.empty()) {
        if (err) *err = "no reference file";
        return "";
    }
    const Pattern p = parse(pattern);
    if (!p.digits) {
        std::error_code ec;
        if (!fs::exists(pattern, ec)) {
            if (err) *err = "can't find " + pattern;
            return "";
        }
        return pattern;
    }
    const auto versions = versionsOnDisk(pattern);
    int v = 0;
    if (version.empty() || version == "latest") {
        if (versions.empty()) {
            if (err) *err = "no versions of " + pattern + " yet";
            return "";
        }
        v = versions.back();
    } else {
        try {
            v = std::stoi(version);
        } catch (...) {
            if (err) *err = "version should be 'latest' or a number, not '" + version + "'";
            return "";
        }
        if (!std::binary_search(versions.begin(), versions.end(), v)) {
            if (err) *err = "version " + std::to_string(v) + " of " + pattern + " doesn't exist";
            return "";
        }
    }
    if (resolvedVersion) *resolvedVersion = v;
    return fileFor(p, v);
}

std::vector<Node*> contents(const Comp& comp, const Node* group) {
    std::set<std::string> names = {group->name};
    for (bool grew = true; grew;) {
        grew = false;
        for (auto& n : comp.nodes)
            if (!n->group.empty() && names.count(n->group) && names.insert(n->name).second) grew = true;
    }
    std::vector<Node*> out;
    for (auto& n : comp.nodes)
        if (n.get() != group && names.count(n->name)) out.push_back(n.get());
    return out;
}

static bool loadMembers(Comp& comp, Node* group, const std::string& path, int version, std::string* err) {
    json file;
    try {
        std::ifstream f(u8(path));
        if (!f) throw std::runtime_error("can't open it");
        file = json::parse(f);
    } catch (const std::exception& e) {
        if (err) *err = path + ": " + e.what();
        return false;
    }
    const json arr = file.value("strata_nodes", json::array());
    if (!arr.is_array() || arr.empty()) {
        if (err) *err = path + " has no nodes";
        return false;
    }
    // the file's group: the Group that isn't inside another one in the file
    std::set<std::string> fileNames;
    for (auto& jn : arr) fileNames.insert(jn.value("name", ""));
    const json* top = nullptr;
    for (auto& jn : arr)
        if (jn.value("type", "") == "Group" && !fileNames.count(jn.value("group", ""))) {
            top = &jn;
            break;
        }
    if (!top) {
        if (err) *err = path + " doesn't hold a group";
        return false;
    }
    if (version == 0 && file.contains("welder_reference")) version = file["welder_reference"].value("version", 0);
    const std::string topName = top->value("name", "");

    // The new members, made first so a bad file leaves the comp as it was.
    std::vector<Node*> old = contents(comp, group);
    std::set<const Node*> oldSet(old.begin(), old.end());
    std::map<std::string, std::string> rename = {{topName, group->name}};
    std::vector<std::pair<Node*, const json*>> made;
    try {
        for (auto& jn : arr) {
            if (&jn == top) continue;
            const std::string name = jn.value("name", "");
            // a member keeps its name when the old copy of it is the one going away
            Node* existing = comp.find(name);
            const bool free = !existing || oldSet.count(existing);
            Node* n = comp.addNode(jn.value("type", "NoOp"), free ? name + "__ref_new" : name, jn.value("params", json::object()),
                                   jn.value("ui", json::object()));
            rename[name] = n->name;
            made.push_back({n, &jn});
        }
    } catch (const std::exception& e) {
        for (auto& [n, jn] : made) comp.removeNode(n);
        if (err) *err = path + ": " + e.what();
        return false;
    }
    for (Node* n : old) comp.removeNode(n);
    // names: drop the temporary suffix now the old members are gone
    for (auto& [n, jn] : made) {
        const std::string want = jn->value("name", "");
        if (n->name != want && n->name.size() > 9 && n->name.compare(n->name.size() - 9, 9, "__ref_new") == 0 && !comp.find(want)) {
            n->name = want;
            rename[want] = want;
        } else {
            rename[want] = n->name;
        }
    }
    for (auto& [n, jn] : made) {
        const std::string g = jn->value("group", "");
        n->group = rename.count(g) ? rename[g] : group->name;
        Comp::renameReferences(n->params.data, rename);
        for (auto& in : jn->value("inputs", json::array())) {
            Node* src = in.is_string() && rename.count(in.get<std::string>()) ? comp.find(rename[in.get<std::string>()]) : nullptr;
            n->inputs.push_back(src);
        }
        if (jn->contains("knob_inputs") && (*jn)["knob_inputs"].is_array())
            for (auto& kv : (*jn)["knob_inputs"])
                if (kv.is_array() && !kv.empty() && kv[0].is_string()) {
                    Node* src = kv.size() > 1 && kv[1].is_string() && rename.count(kv[1].get<std::string>())
                                    ? comp.find(rename[kv[1].get<std::string>()]) : nullptr;
                    n->knobInputs.push_back({kv[0].get<std::string>(), src});
                }
        n->paramsChanged();
    }
    // The group's own knobs: the file's (new knobs, new defaults), with the artist's values kept.
    json params = top->value("params", json::object());
    if (!params.is_object()) params = json::object();
    params.erase("gizmo");
    for (auto& [k, v] : group->params.data.items())
        if (k != "knobs") params[k] = v;
    params["ref_loaded"] = version;
    params["ref_loaded_file"] = fs::path(path).filename().string();
    Comp::renameReferences(params, rename);
    group->params.data = params;
    group->paramsChanged();
    return true;
}

bool reload(Comp& comp, Node* group, std::string* err) {
    if (!group || group->type != "Group") {
        if (err) *err = "not a group";
        return false;
    }
    int version = 0;
    const auto path = resolveFile(absoluteFor(comp, group->params.str("ref_file")),
                                  group->params.str("ref_version", "latest"), &version, err);
    return !path.empty() && loadMembers(comp, group, path, version, err);
}

int reloadAll(Comp& comp) {
    using Children = std::map<std::string, std::vector<std::string>>;
    auto isLinked = [](const Node& n) { return n.type == "Group" && !n.params.str("ref_file").empty(); };
    std::set<std::string> containers;
    bool hasReferences = false;
    for (const auto& n : comp.nodes) {
        if (!n->group.empty()) containers.insert(n->group);
        if (isLinked(*n)) hasReferences = true;
    }
    if (!hasReferences) return 0;
    Children children;
    for (const auto& n : comp.nodes)
        if (containers.count(n->name) || isLinked(*n)) children[n->group].push_back(n->name);
    int done = 0;
    std::vector<fs::path> sourceFiles;
    std::set<std::string> visited;
    std::function<void(const std::string&, const Children&)> visit = [&](const std::string& name, const Children& tree) {
        if (!visited.insert(name).second) return;
        Node* group = comp.find(name);
        if (!group) return;
        if (isLinked(*group)) {
            int version = 0;
            std::string err;
            const auto path = resolveFile(absoluteFor(comp, group->params.str("ref_file")),
                                          group->params.str("ref_version", "latest"), &version, &err);
            const auto file = u8(path);
            for (const auto& ancestor : sourceFiles) {
                std::error_code ec;
                if (fs::equivalent(ancestor, file, ec)) {
                    comp.warnings.push_back(name + ": circular group reference to " + path);
                    return;
                }
            }
            if (!path.empty() && loadMembers(comp, group, path, version, &err)) {
                ++done;
                // A parent may add, rename or remove children. Traverse the newly loaded hierarchy.
                Children updated;
                for (const auto* member : contents(comp, group)) updated[member->group].push_back(member->name);
                sourceFiles.push_back(file);
                for (const auto& child : updated[name]) visit(child, updated);
                sourceFiles.pop_back();
                return;
            }
            comp.warnings.push_back(name + ": kept the saved copy of its contents (" + err + ")");
        }
        const auto it = tree.find(name);
        if (it != tree.end()) for (const auto& child : it->second) visit(child, tree);
    };
    for (const auto& name : children[""]) visit(name, children);
    return done;
}

bool publish(Comp& comp, Node* group, std::string* outPath, int* outVersion, std::string* err) {
    if (!group || group->type != "Group") {
        if (err) *err = "select a group";
        return false;
    }
    const std::string pattern = absoluteFor(comp, group->params.str("ref_file"));
    if (pattern.empty()) {
        if (err) *err = "set the reference file first (e.g. //server/tools/" + group->name + "/" + group->name + "_v###.sgizmo)";
        return false;
    }
    const Pattern p = parse(pattern);
    int version = 1;
    std::string path = pattern;
    if (p.digits) {
        const auto v = versionsOnDisk(pattern);
        version = v.empty() ? 1 : v.back() + 1;
    }
    // the group and its members, as a saved gizmo has them
    std::vector<Node*> members = contents(comp, group);
    std::set<std::string> names = {group->name};
    for (Node* n : members) names.insert(n->name);
    json arr = json::array();
    auto add = [&](Node* n) {
        json params = n->params.data;
        if (n == group)
            for (const char* k : {"ref_file", "ref_version", "ref_loaded", "ref_loaded_file"}) params.erase(k);
        json jn = {{"name", n->name}, {"type", n->type}, {"params", params}, {"ui", n->ui}};
        if (names.count(n->group)) jn["group"] = n->group;
        jn["inputs"] = json::array();
        for (Node* in : n->inputs) jn["inputs"].push_back(in && names.count(in->name) ? json(in->name) : json(nullptr));
        if (!n->knobInputs.empty()) {
            jn["knob_inputs"] = json::array();
            for (auto& [k, in] : n->knobInputs) jn["knob_inputs"].push_back({k, in && names.count(in->name) ? json(in->name) : json(nullptr)});
        }
        arr.push_back(jn);
    };
    add(group);
    for (Node* n : members) add(n);
    std::error_code ec;
    auto fail = [&](const std::string& reason) {
        if (err) *err = path + ": " + reason;
        return false;
    };
    if (!p.dir.empty()) fs::create_directories(p.dir, ec);
    if (ec) return fail(ec.message());
    for (;; ++version) {
        if (version > 999999999) return fail("no version numbers available");
        if (p.digits) path = fileFor(p, version);
        const fs::path dest = u8(path);
        fs::path lock = dest;
        lock += ".publishing";
        // Directory creation is exclusive, including on shared filesystems. A publisher owns
        // its staging file until the complete, closed file is renamed into the version list.
        if (!fs::create_directory(lock, ec)) {
            if (ec) return fail(ec.message());
            if (p.digits) continue;
            return fail("another publish is in progress");
        }
        struct Staging {
            fs::path dir, file;
            ~Staging() {
                std::error_code ignored;
                fs::remove(file, ignored);
                fs::remove(dir, ignored);
            }
        } stage{lock, lock / "group.tmp"};
        const bool exists = fs::exists(dest, ec);
        if (ec) return fail(ec.message());
        if (exists && p.digits) continue;
        if (exists) {
            try {
                std::ifstream previous(dest);
                version = json::parse(previous).value("welder_reference", json::object()).value("version", 0) + 1;
            } catch (const std::exception& e) {
                return fail(e.what());
            }
        }
        json out = {{"strata_nodes", arr}, {"welder_reference", {{"version", version}, {"published", now()},
                                                                 {"by", userName()}, {"from", comp.scriptPath}}}};
        std::ofstream f(stage.file, std::ios::binary);
        f << out.dump(1);
        f.close();
        if (!f) return fail("could not write the staged group");
#ifdef _WIN32
        if (!MoveFileExW(stage.file.c_str(), dest.c_str(), p.digits ? 0 : MOVEFILE_REPLACE_EXISTING))
            ec = std::error_code(GetLastError(), std::system_category());
#else
        fs::rename(stage.file, dest, ec);
#endif
        if (ec) return fail(ec.message());
        break;
    }
    group->params.data["ref_loaded"] = version;
    group->params.data["ref_loaded_file"] = fs::path(path).filename().string();
    if (outPath) *outPath = path;
    if (outVersion) *outVersion = version;
    return true;
}

void makeLocal(Node* group) {
    if (!group) return;
    for (const char* k : {"ref_file", "ref_version", "ref_loaded", "ref_loaded_file"}) group->params.data.erase(k);
    group->paramsChanged();
}

}  // namespace strata::refs
