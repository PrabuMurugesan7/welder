// Project Settings panel (the classic Root node): frame range, fps, format, proxy,
// project directory. Opened with S over the node graph or Edit > Project Settings.
#include <cmath>
#include <algorithm>
#include <cstring>

#include "AudioPlayer.h"
#include "Panels.h"
#include "PanelKit.h"
#include "color/Color.h"
#include "imgui_internal.h"

namespace strata::ui {

const std::vector<NamedFormat>& namedFormats() {
    // the classic standard format names, so imported scripts and muscle memory line up.
    static const std::vector<NamedFormat> v = {
        {"HD_1080", 1920, 1080, 1.0},        {"HD_720", 1280, 720, 1.0},
        {"UHD_4K", 3840, 2160, 1.0},         {"2K_DCP", 2048, 1080, 1.0},
        {"4K_DCP", 4096, 2160, 1.0},         {"2K_Super_35(full-ap)", 2048, 1556, 1.0},
        {"4K_Super_35(full-ap)", 4096, 3112, 1.0}, {"2K_Cinemascope", 2048, 858, 1.0},
        {"4K_Cinemascope", 4096, 1716, 1.0}, {"1K_Super_35(full-ap)", 1024, 778, 1.0},
        {"PAL", 720, 576, 1.09},             {"NTSC", 720, 486, 0.91},
        {"square_512", 512, 512, 1.0},       {"square_1K", 1024, 1024, 1.0},
        {"square_2K", 2048, 2048, 1.0},      {"PC_Video", 640, 480, 1.0},
    };
    return v;
}

namespace {

const double kFpsPresets[] = {23.976, 24, 25, 29.97, 30, 48, 50, 59.94, 60};

// Queue an edit of the project with an undo step.
void projectEdit(App& app, std::function<void(Comp&)> fn) {
    app.checkpoint();
    app.edit(std::move(fn));
}

struct ProjectHint {
    const char* name;
    const char* access;
    const char* help = nullptr;
};

void projectTooltip(const ProjectHint& hint) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        kit::scriptingTooltip(hint.name, hint.access, hint.help);
}

void label(const char* text, const ProjectHint* hint = nullptr) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    if (hint) projectTooltip(*hint);
    ImGui::SameLine(150);
}

}  // namespace

void drawProjectPanel(App& app, UiState& ui, bool* keepOpen) {
    Comp& c = *app.comp;
    ImGui::PushID("project");
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.32f, 0.32f, 0.36f, 1));
    bool open = ImGui::CollapsingHeader("Project Settings###hdr", keepOpen, ImGuiTreeNodeFlags_DefaultOpen);
    ImGui::PopStyleColor();
    if (!open) {
        ImGui::PopID();
        return;
    }
    ImGui::Indent(6);

    // ---- name
    {
        const ProjectHint nameHint{"name", "welder.comp().info()[\"name\"]"};
        label("name", &nameHint);
        static std::string buf;
        if (ImGui::GetActiveID() != ImGui::GetID("##name")) buf = c.project.name;
        char tmp[256];
        std::strncpy(tmp, buf.c_str(), sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
        ImGui::SetNextItemWidth(260);
        ImGui::InputText("##name", tmp, sizeof(tmp));
        projectTooltip(nameHint);
        buf = tmp;
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            std::string v = buf;
            projectEdit(app, [v](Comp& cc) { cc.project.name = v; });
        }
    }

    ImGui::SeparatorText("frame range");
    {
        const ProjectHint rangeHint{"first_frame / last_frame", "welder.comp().frame_range"};
        label("frame range", &rangeHint);
        int fr[2] = {(int)c.firstFrame, (int)c.lastFrame};
        ImGui::SetNextItemWidth(160);
        ImGui::InputInt2("##range", fr);
        projectTooltip(rangeHint);
        if (ImGui::IsItemDeactivatedAfterEdit() && fr[1] >= fr[0]) {
            projectEdit(app, [fr](Comp& cc) {
                cc.firstFrame = fr[0];
                cc.lastFrame = fr[1];
            });
        }
        ImGui::SameLine();
        bool lock = c.project.lockRange;
        if (ImGui::Checkbox("lock range", &lock)) projectEdit(app, [lock](Comp& cc) { cc.project.lockRange = lock; });
        projectTooltip({"lock_range", "welder.comp().info()[\"lock_range\"]",
                        "Stop the timeline's range fields from changing the project frame range."});

        const ProjectHint fpsHint{"fps", "welder.comp().fps"};
        label("fps", &fpsHint);
        float fps = (float)c.fps;
        ImGui::SetNextItemWidth(90);
        ImGui::InputFloat("##fps", &fps, 0, 0, "%.3f");
        projectTooltip(fpsHint);
        if (ImGui::IsItemDeactivatedAfterEdit() && fps > 0) projectEdit(app, [fps](Comp& cc) { cc.fps = fps; });
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        if (ImGui::BeginCombo("##fpspreset", "presets")) {
            for (double p : kFpsPresets) {
                char t[16];
                std::snprintf(t, sizeof(t), "%g", p);
                if (ImGui::Selectable(t, std::fabs(c.fps - p) < 1e-3)) projectEdit(app, [p](Comp& cc) { cc.fps = p; });
            }
            ImGui::EndCombo();
        }

        const ProjectHint inOutHint{"in_point / out_point", "welder.comp().info()[\"in_point\"]\nwelder.comp().info()[\"out_point\"]"};
        label("in / out", &inOutHint);
        if (c.project.hasInOut) {
            ImGui::Text("%g - %g", c.project.inPoint, c.project.outPoint);
            projectTooltip(inOutHint);
            ImGui::SameLine();
            if (ImGui::SmallButton("clear")) projectEdit(app, [](Comp& cc) { cc.project.hasInOut = false; });
        } else {
            ImGui::TextDisabled("not set (I / O over the viewer)");
            projectTooltip(inOutHint);
        }
    }

    ImGui::SeparatorText("format");
    {
        const ProjectHint formatHint{"format_name", "welder.comp().info()[\"format_name\"]"};
        label("full size format", &formatHint);
        std::string cur = c.formatName;
        if (cur.empty())
            for (auto& f : namedFormats())
                if (f.w == c.format.width && f.h == c.format.height && std::fabs(f.par - c.format.pixelAspect) < 1e-3) cur = f.name;
        if (cur.empty()) cur = "custom";
        char cbuf[96];
        std::snprintf(cbuf, sizeof(cbuf), "%s  %dx%d", cur.c_str(), c.format.width, c.format.height);
        ImGui::SetNextItemWidth(260);
        if (ImGui::BeginCombo("##format", cbuf)) {
            for (auto& f : namedFormats()) {
                char t[96];
                std::snprintf(t, sizeof(t), "%-22s %dx%d%s", f.name.c_str(), f.w, f.h, f.par != 1.0 ? "  (non-square)" : "");
                if (ImGui::Selectable(t, f.name == cur)) {
                    NamedFormat nf = f;
                    projectEdit(app, [nf](Comp& cc) {
                        cc.format.width = nf.w;
                        cc.format.height = nf.h;
                        cc.format.pixelAspect = nf.par;
                        cc.formatName = nf.name;
                    });
                }
            }
            ImGui::EndCombo();
        } else projectTooltip(formatHint);
        const ProjectHint sizeHint{"width / height", "welder.comp().width\nwelder.comp().height"};
        label("size", &sizeHint);
        int wh[2] = {c.format.width, c.format.height};
        ImGui::SetNextItemWidth(160);
        ImGui::InputInt2("##wh", wh);
        projectTooltip(sizeHint);
        if (ImGui::IsItemDeactivatedAfterEdit() && wh[0] > 0 && wh[1] > 0) {
            projectEdit(app, [wh](Comp& cc) {
                cc.format.width = wh[0];
                cc.format.height = wh[1];
                cc.formatName.clear();
                for (auto& f : namedFormats())
                    if (f.w == wh[0] && f.h == wh[1] && f.par == cc.format.pixelAspect) cc.formatName = f.name;
            });
        }
        const ProjectHint aspectHint{"pixel_aspect", "welder.comp().info()[\"pixel_aspect\"]"};
        label("pixel aspect", &aspectHint);
        float par = (float)c.format.pixelAspect;
        ImGui::SetNextItemWidth(90);
        ImGui::InputFloat("##par", &par, 0, 0, "%.3f");
        projectTooltip(aspectHint);
        if (ImGui::IsItemDeactivatedAfterEdit() && par > 0) projectEdit(app, [par](Comp& cc) { cc.format.pixelAspect = par; });
    }

    ImGui::SeparatorText("proxy");
    {
        const ProjectHint proxyHint{"proxy_mode", "welder.comp().info()[\"proxy_mode\"]", "Ctrl+P. The viewer renders at the proxy scale. Write renders stay full size."};
        label("proxy mode", &proxyHint);
        bool pm = c.project.proxyMode;
        if (ImGui::Checkbox("##proxy", &pm)) projectEdit(app, [pm](Comp& cc) { cc.project.proxyMode = pm; });
        projectTooltip(proxyHint);
        ImGui::SameLine(200);
        const ProjectHint scaleHint{"proxy_scale", "welder.comp().info()[\"proxy_scale\"]"};
        ImGui::TextUnformatted("proxy scale");
        projectTooltip(scaleHint);
        ImGui::SameLine();
        const double scales[] = {0.5, 0.25, 0.125};
        const char* names[] = {"1/2", "1/4", "1/8"};
        int cur = 0;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(c.project.proxyScale - scales[i]) < 1e-6) cur = i;
        ImGui::SetNextItemWidth(70);
        if (ImGui::Combo("##pscale", &cur, names, 3)) {
            double s = scales[cur];
            projectEdit(app, [s](Comp& cc) { cc.project.proxyScale = s; });
        } else projectTooltip(scaleHint);
    }

    ImGui::SeparatorText("files");
    {
        const ProjectHint directoryHint{"project_directory", "welder.comp().info()[\"project_directory\"]", "Relative paths in Read and Write nodes resolve against this folder."};
        label("project directory", &directoryHint);
        static std::string buf;
        if (ImGui::GetActiveID() != ImGui::GetID("##pdir")) buf = c.project.projectDir;
        char tmp[1024];
        std::strncpy(tmp, buf.c_str(), sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 4.5f);
        ImGui::InputTextWithHint("##pdir", "(the comp's folder)", tmp, sizeof(tmp));
        buf = tmp;
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            std::string v = buf;
            projectEdit(app, [v](Comp& cc) { cc.project.projectDir = v; });
        }
        projectTooltip(directoryHint);
        ImGui::SameLine();
        if (ImGui::SmallButton("browse##pdir"))  // #166
            openFolderDialog(ui, "Project directory", [&app](const std::string& d) {
                projectEdit(app, [d](Comp& cc) { cc.project.projectDir = d; });
            });
    }

    ImGui::SeparatorText("audio");
    {
        const ProjectHint audioFileHint{"audio_file", "welder.comp().info()[\"audio_file\"]", "The sound track used for timeline playback and movie Writes without a separate audio file."};
        const ProjectHint startHint{"audio_start", "welder.comp().info()[\"audio_start\"]", "The project frame where the sound track starts."};
        const ProjectHint gainHint{"audio_gain_db", "welder.comp().info()[\"audio_gain_db\"]", "Adjust the sound track volume in decibels."};
        const ProjectHint muteHint{"audio_mute", "welder.comp().info()[\"audio_mute\"]", "Mute the project sound track."};
        label("audio file", &audioFileHint);
        static std::string buf;
        if (ImGui::GetActiveID() != ImGui::GetID("##audio")) buf = c.project.audioFile;
        char tmp[1024];
        std::strncpy(tmp, buf.c_str(), sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        ImGui::InputTextWithHint("##audio", "(none) a .wav / .aif / .mp3 / .flac, or a movie with sound", tmp, sizeof(tmp));
        buf = tmp;
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            std::string v = buf;
            projectEdit(app, [v](Comp& cc) { cc.project.audioFile = v; });
        }
        projectTooltip(audioFileHint);
        label("starts at frame", &startHint);
        float st = (float)c.project.audioStart;
        ImGui::SetNextItemWidth(90);
        ImGui::InputFloat("##astart", &st, 0, 0, "%g");
        if (ImGui::IsItemDeactivatedAfterEdit()) projectEdit(app, [st](Comp& cc) { cc.project.audioStart = st; });
        projectTooltip(startHint);
        ImGui::SameLine(260);
        ImGui::TextUnformatted("gain dB");
        projectTooltip(gainHint);
        ImGui::SameLine();
        float g = (float)c.project.audioGainDb;
        ImGui::SetNextItemWidth(70);
        ImGui::InputFloat("##again", &g, 0, 0, "%.1f");
        if (ImGui::IsItemDeactivatedAfterEdit()) projectEdit(app, [g](Comp& cc) { cc.project.audioGainDb = std::clamp(g, -60.0f, 24.0f); });
        projectTooltip(gainHint);
        ImGui::SameLine();
        bool mute = c.project.audioMute;
        if (ImGui::Checkbox("mute", &mute)) projectEdit(app, [mute](Comp& cc) { cc.project.audioMute = mute; });
        projectTooltip(muteHint);
        if (!c.project.audioFile.empty()) {
            label("");
            AudioPlayer& ap = audioPlayer();
            const std::string err = ap.error();
            if (ap.loading()) {
                ImGui::TextDisabled("reading...");
            } else if (!err.empty()) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", err.c_str());
                ImGui::PopTextWrapPos();
            } else if (auto t = ap.track()) {
                const double s = t->audio->seconds();
                ImGui::TextDisabled("%d:%05.2f, %.0f frames at %g fps", (int)(s / 60), std::fmod(s, 60.0), s * c.fps, c.fps);
            }
        }
    }
    ImGui::SeparatorText("context variables");
    ImGui::PushID("ctxvars");  // its rows' ids (0, 1 ... + "x") are the audio rows' too (#166)
    {
        ImGui::TextDisabled("${name} in file paths: these, then comp, version, user, date, project");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Write /shots/${shot}/comp/${shot}_v${version}.####.exr and it follows the shot and the comp's version.\n"
                              "The environment's WELDER_<NAME> (WELDER_SHOT...) wins over a value set here, so a pipeline can set them.\n"
                              "Built in: comp (the script's name), version (its v###), user, date (YYYYMMDD), project (its name).");
        std::vector<std::pair<std::string, std::string>> vars(c.project.vars.begin(), c.project.vars.end());
        const ProjectHint contextHint{"context", "welder.comp().info()[\"context\"]"};
        int row = 0;
        for (auto& [k, v] : vars) {
            ImGui::PushID(row++);
            char kb[64], vb[512];
            std::snprintf(kb, sizeof kb, "%s", k.c_str());
            std::snprintf(vb, sizeof vb, "%s", v.c_str());
            ImGui::SetNextItemWidth(110);
            ImGui::InputText("##k", kb, sizeof kb, ImGuiInputTextFlags_CharsNoBlank);
            projectTooltip(contextHint);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const std::string ok = k, nk = kb, val = v;
                projectEdit(app, [ok, nk, val](Comp& cc) {
                    cc.project.vars.erase(ok);
                    if (!nk.empty()) cc.project.vars[nk] = val;
                });
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28);
            ImGui::InputText("##v", vb, sizeof vb);
            projectTooltip(contextHint);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const std::string key = k, val = vb;
                projectEdit(app, [key, val](Comp& cc) { cc.project.vars[key] = val; });
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) {
                const std::string key = k;
                projectEdit(app, [key](Comp& cc) { cc.project.vars.erase(key); });
            }
            ImGui::PopID();
        }
        if (ImGui::SmallButton("+ variable")) {
            std::string nk = "shot";
            for (int i = 2; c.project.vars.count(nk); ++i) nk = "var" + std::to_string(i);
            projectEdit(app, [nk](Comp& cc) { cc.project.vars[nk] = ""; });
        }
    }
    ImGui::PopID();

    ImGui::SeparatorText("edit mode");
    ImGui::PushID("editmode");
    drawEditSection(app, ui);
    ImGui::PopID();

    ImGui::SeparatorText("audio");
    ImGui::PushID("audio");
    drawAudioSection(app, ui);
    ImGui::PopID();

    ImGui::SeparatorText("color (OpenColorIO)");
    {
        std::string cfg = color::configOf(&c);
        auto selectConfig = [&app](const std::string& path) {
            projectEdit(app, [path](Comp& comp) {
                comp.project.ocioConfig = path;
                color::matchProjectSpaces(comp);
            });
        };
        // config: built-in ones or a file
        const ProjectHint ocioHint{"ocio_config", "welder.comp().info()[\"ocio_config\"]", "An .ocio file or a built-in config, such as ocio://studio-config-latest."};
        label("OCIO config", &ocioHint);
        static std::string cbuf;
        if (ImGui::GetActiveID() != ImGui::GetID("##ocfg")) cbuf = c.project.ocioConfig;
        char tmp[1024];
        std::strncpy(tmp, cbuf.c_str(), sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
        ImGui::SetNextItemWidth(std::max(60.f, ImGui::GetContentRegionAvail().x - 135));
        ImGui::InputTextWithHint("##ocfg", "ocio://studio-config-latest", tmp, sizeof(tmp));
        cbuf = tmp;
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            selectConfig(cbuf);
        }
        projectTooltip(ocioHint);
        ImGui::SameLine();
        if (ImGui::SmallButton("Choose..."))
            openFileDialog(ui, "OCIO configuration", false, {".ocio"}, selectConfig);
        ImGui::SameLine();
        if (ImGui::SmallButton("built-in")) ImGui::OpenPopup("ocfgs");
        if (ImGui::BeginPopup("ocfgs")) {
            for (const char* o : {"ocio://studio-config-latest", "ocio://cg-config-latest"})
                if (ImGui::Selectable(o)) {
                    selectConfig(o);
                }
            ImGui::EndPopup();
        }
        std::string err = color::configError(cfg);
        if (!err.empty()) {
            label("");
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", err.c_str());
            ImGui::PopTextWrapPos();
        }
        auto spaceCombo = [&](const char* lbl, const char* id, const std::string& cur, auto setter, const ProjectHint& hint) {
            label(lbl, &hint);
            ImGui::SetNextItemWidth(std::min(280.0f, ImGui::GetContentRegionAvail().x));
            if (ImGui::BeginCombo(id, cur.c_str(), ImGuiComboFlags_HeightLarge)) {
                std::string fam = "\x01";
                for (auto& sp : color::spaces(cfg)) {
                    if (sp.family != fam) {
                        fam = sp.family;
                        ImGui::SeparatorText(fam.empty() ? "other" : fam.c_str());
                    }
                    if (ImGui::Selectable(sp.name.c_str(), sp.name == cur)) setter(sp.name);
                }
                ImGui::EndCombo();
            } else projectTooltip(hint);
        };
        spaceCombo("working space", "##work", c.project.workingSpace,
                   [&](const std::string& v) { projectEdit(app, [v](Comp& cc) { cc.project.workingSpace = v; }); },
                   {"working_space", "welder.comp().info()[\"working_space\"]",
                    "The scene-linear space nodes compute in. ACEScg is a common choice."});
        spaceCombo("8/16-bit files", "##int", c.project.integerSpace,
                   [&](const std::string& v) { projectEdit(app, [v](Comp& cc) { cc.project.integerSpace = v; }); },
                   {"integer_space", "welder.comp().info()[\"integer_space\"]",
                    "Default colour space for PNG, JPEG, TGA and BMP. EXR and HDR default to the working space."});
        const ProjectHint viewerHint{"viewer_display / viewer_view", "welder.comp().info()[\"viewer_display\"]\nwelder.comp().info()[\"viewer_view\"]", "Change it in the Viewer toolbar."};
        label("viewer", &viewerHint);
        std::string d = c.project.viewerDisplay.empty() ? color::defaultDisplay(cfg) : c.project.viewerDisplay;
        std::string v = c.project.viewerView.empty() ? color::defaultView(cfg, d) : c.project.viewerView;
        ImGui::TextUnformatted((v + "  (" + d + ")").c_str());
        projectTooltip(viewerHint);
        if (!color::haveOCIO()) {
            label("");
            ImGui::TextDisabled("built without OpenColorIO: linear / sRGB only");
        }
    }
    ImGui::Unindent(6);
    ImGui::Spacing();
    ImGui::PopID();
}

}  // namespace strata::ui
