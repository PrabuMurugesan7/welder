// The Script Editor (Scripts > Script Editor) and the Scripts menu: Python run from the editor
// through ScriptRunner. The editor's text is kept in <config>/script_editor.py between sessions.
#include <algorithm>
#include <filesystem>
#include <map>
#include <fstream>

#include "Panels.h"
#include "imgui_internal.h"
#include "PanelKit.h"
#include "FontRendering.h"
#include "ScriptRunner.h"
#include "core/Brand.h"
#include "ml/ML.h"

namespace strata::ui {

namespace fs = std::filesystem;

namespace {

struct EditorState {
    std::string code;
    bool loaded = false;
    bool dirty = false;          // not written to script_editor.py yet
    std::string file;            // the .py it was opened from / saved to ("" = the scratch buffer)
    std::string outputText;
    uint64_t shownSerial = 0;
    float outputRatio = 0.42f;
    bool history=true;
    bool wasRunning=false;
    bool follow = true;          // the output scrolls with new lines
};
EditorState& ed() {
    static EditorState s;
    return s;
}

fs::path scratchPath() { return fs::path(brand::configDir()) / "script_editor.py"; }

const char* kInitExample =
    "# init.py: runs when Welder starts (Preferences > Python can turn that off).\n"
    "# Handlers registered with welder.on() run when the editor's events happen, once\n"
    "# welder.run_callbacks() is reached. Scripts > Restart Callbacks reloads this file.\n"
    "import welder\n"
    "\n"
    "\n"
    "@welder.on(\"comp_saved\")\n"
    "def saved(event):\n"
    "    print(\"saved\", event.path)\n"
    "\n"
    "\n"
    "@welder.on(\"node_created\", type=\"Write\")\n"
    "def new_write(event):\n"
    "    event.node[\"file\"] = \"render/\" + event.node.name + \".####.exr\"\n"
    "\n"
    "\n"
    "welder.run_callbacks()\n";

const char* kExample =
    "# Python in Welder: the welder module drives the open comp.\n"
    "# Ctrl+Enter runs this (or the selected lines). docs/PYTHON.md has the whole API.\n"
    "import welder\n"
    "\n"
    "comp = welder.comp()\n"
    "for node in comp.nodes():\n"
    "    print(node.name, node.type)\n";

void load() {
    EditorState& s = ed();
    if (s.loaded) return;
    s.loaded = true;
    std::ifstream f(scratchPath(), std::ios::binary);
    if (f) s.code.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    else s.code = kExample;
}

void saveScratch() {
    EditorState& s = ed();
    if (!s.dirty || !s.history) return;
    std::error_code ec;
    fs::create_directories(scratchPath().parent_path(), ec);
    std::ofstream f(scratchPath(), std::ios::binary);
    f << s.code;
    s.dirty = false;
}

int resizeCb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = (std::string*)d->UserData;
        str->resize((size_t)d->BufTextLen);
        d->Buf = str->data();
    }
    return 0;
}

// The selected text of the code box (ImGui keeps it in its text-edit state), "" when none.
std::string selectedCode(ImGuiID id) {
    ImGuiInputTextState* st = ImGui::GetInputTextState(id);
    if (!st || !st->HasSelection()) return "";
    int a = std::min(st->GetSelectionStart(), st->GetSelectionEnd());
    int b = std::max(st->GetSelectionStart(), st->GetSelectionEnd());
    const std::string& code = ed().code;
    a = std::clamp(a, 0, (int)code.size());
    b = std::clamp(b, 0, (int)code.size());
    std::string sel = code.substr((size_t)a, (size_t)(b - a));
    // lines picked from the middle of a block: drop their common indent so they run on their own
    size_t indent = std::string::npos, pos = 0;
    while (pos < sel.size()) {
        size_t e = sel.find('\n', pos);
        if (e == std::string::npos) e = sel.size();
        size_t i = sel.find_first_not_of(" \t", pos);
        if (i != std::string::npos && i < e) indent = std::min(indent, i - pos);
        pos = e + 1;
    }
    if (indent && indent != std::string::npos) {
        std::string out;
        pos = 0;
        while (pos < sel.size()) {
            size_t e = sel.find('\n', pos);
            if (e == std::string::npos) e = sel.size();
            std::string line = sel.substr(pos, e - pos);
            out += line.size() >= indent ? line.substr(indent) : std::string();
            out += '\n';
            pos = e + 1;
        }
        sel = out;
    }
    return sel;
}

void runBuffer(App& app, ImGuiID codeId) {
    ScriptRunner& r = ScriptRunner::instance();
    saveScratch();
    std::string sel = selectedCode(codeId);
    const std::string label = ed().file.empty() ? "Script Editor" : fs::path(ed().file).filename().string();
    const std::string code=sel.empty()?ed().code:sel;
    if(app.preferences.value("script_echo",false))app.message(code);
    r.runCode(app,code,sel.empty()?label:label+" (selection)");
}

}  // namespace

void drawScriptEditor(App& app, UiState& ui) {
    ScriptRunner& r = ScriptRunner::instance();
    if (!ui.showScriptEditor) {
        saveScratch();
        return;
    }
    ed().history=app.preferences.value("script_history",true);
    if(!ed().history&&!ed().loaded){ed().loaded=true;ed().code=kExample;}
    load();
    EditorState& s = ed();
    if(s.wasRunning && !r.running() && r.lastExitCode()==0 && app.preferences.value("script_clear_success",false)){s.code.clear();s.dirty=true;}
    s.wasRunning=r.running();
    if (ui.maximized.empty())
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 46, ImGui::GetFontSize() * 34), ImGuiCond_FirstUseEver);
    bool open = true;
    if (!ImGui::Begin(ui.win("Script Editor").c_str(), &open)) {
        ImGui::End();
        if (!open) ui.showScriptEditor = false;
        return;
    }
    ui.noteHover("Script Editor");
    const ImGuiID codeId = ImGui::GetID("##code");
    const bool running = r.running();
    // ---- toolbar
    ImGui::BeginDisabled(running);
    if (ImGui::Button("Run")) runBuffer(app, codeId);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Run the script (Ctrl+Enter). With lines selected, only those. The whole run is one undo step.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (ImGui::Button("Stop")) r.stop();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Open...")) {
        openFileDialog(ui, "Open a Python script", false, {".py"}, [](const std::string& p) {
            std::ifstream f(p, std::ios::binary);
            if (!f) return;
            ed().code.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            ed().file = p;
            ed().dirty = true;
        }, ScriptRunner::scriptDirs().front());
    }
    ImGui::SameLine();
    if (ImGui::Button("Save As...")) {
        openFileDialog(ui, "Save the script", true, {".py"}, [&app](const std::string& p) {
            std::ofstream f(p, std::ios::binary);
            f << ed().code;
            if (f) {
                ed().file = p;
                app.message("saved " + p);
            } else {
                app.message("error: cannot write " + p);
            }
        }, ScriptRunner::scriptDirs().front());
    }
    if (!s.file.empty()) {
        ImGui::SameLine();
        const bool isInit = fs::path(s.file) == fs::path(ScriptRunner::initPath());
        if (ImGui::Button(isInit ? "Save and Restart Callbacks" : "Save")) {
            std::error_code ec;
            fs::create_directories(fs::path(s.file).parent_path(), ec);
            std::ofstream f(s.file, std::ios::binary);
            f << s.code;
            f.close();  // (written out before init.py runs again)
            if (!f) app.message("error: cannot write " + s.file);
            else if (isInit) ScriptRunner::callbacks().restart(app);
            else app.message("saved " + s.file);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(isInit ? "Write init.py and run it again: its welder.on() callbacks replace the old ones" : "Write %s",
                              s.file.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear Output")) r.clearOutput();
    if (running) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.5f, 1), "running %s", r.current().c_str());
    } else if (!s.file.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", fs::path(s.file).filename().string().c_str());
    }
    if (ScriptRunner& cb = ScriptRunner::callbacks(); cb.running()) {
        ImGui::SameLine();
        ImGui::TextDisabled(cb.watchCount() ? "| callbacks on (%d)" : "| init.py running", cb.watchCount());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("init.py is connected: its welder.on() handlers run as events happen (Scripts menu: stop or restart)");
    }
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float dividerHeight = std::max(4.0f, ImGui::GetFontSize() * 0.35f);
    const float paneHeight = std::max(2.0f, available.y - dividerHeight - 2 * spacing);
    const float minHeight = std::min(paneHeight * 0.5f, ImGui::GetTextLineHeight() * 3);
    float outputHeight = std::clamp(paneHeight * s.outputRatio, minHeight, paneHeight - minHeight);
    float codeHeight = paneHeight - outputHeight;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float dividerY = top.y + outputHeight + spacing;
    const ImRect divider(top.x, dividerY, top.x + std::max(1.0f, available.x), dividerY + dividerHeight);
    if (ImGui::SplitterBehavior(divider, ImGui::GetID("##outputDivider"), ImGuiAxis_Y,
                                &outputHeight, &codeHeight, minHeight, minHeight, 0.0f, 0.0f))
        s.outputRatio = outputHeight / paneHeight;

    const ImGuiID outputId = ImGui::GetID("##out");
    const bool outputActive = ImGui::GetActiveID() == outputId;
    const ImGuiInputTextState* outputState = outputActive ? ImGui::GetInputTextState(outputId) : nullptr;
    // Keep selection offsets stable while the runner appends or trims its log.
    const bool outputChanged = r.outputSerial() != s.shownSerial && !(outputState && outputState->HasSelection());
    if (outputChanged) {
        s.outputText = r.output();
        s.shownSerial = r.outputSerial();
    }

    ImGui::PushFont(preferenceFont(app.preferences.value("script_font", std::string("Courier New"))),
                    uiFontPixels(app.preferences.value("script_font_size", 10.f), theme().uiScale));
    ImGuiWindow* parent = ImGui::GetCurrentWindow();
    const int childCount = parent->DC.ChildWindows.Size;
    ImGui::InputTextMultiline("##out", s.outputText.data(), s.outputText.size() + 1, ImVec2(-1, outputHeight),
                              ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    if (parent->DC.ChildWindows.Size > childCount) {
        ImGuiWindow* output = parent->DC.ChildWindows.back();
        if (output->ChildId == outputId) {
            const bool atBottom = output->Scroll.y >= output->ScrollMax.y - 5;
            if (outputChanged && s.follow && !ImGui::IsItemActive() && atBottom)
                ImGui::SetScrollY(output, output->DC.CursorMaxPos.y - output->DC.CursorStartPos.y);
            s.follow = atBottom;
        }
    }
    ImGui::Dummy(ImVec2(std::max(1.0f, available.x), dividerHeight));

    const ImGuiID runShortcutId = ImGui::GetID("##runShortcut");
    bool runRequested = false;
    if (ImGui::GetActiveID() == codeId && ImGui::GetIO().KeyCtrl) {
        for (ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter}) {
            if (ImGui::IsKeyPressed(key, ImGuiInputFlags_None, codeId)) {
                // Consume Ctrl+Enter before the multiline widget uses it to finish editing.
                ImGui::SetKeyOwner(key, runShortcutId, ImGuiInputFlags_LockUntilRelease);
                runRequested = true;
            }
        }
    }
    if (ImGui::InputTextMultiline("##code", s.code.data(), s.code.capacity() + 1, ImVec2(-1, std::max(1.0f, codeHeight)),
                                  ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackResize, resizeCb, &s.code))
        s.dirty = true;
    ImGui::PopFont();
    if (ImGui::IsItemDeactivated()) saveScratch();
    if (runRequested && !r.running()) runBuffer(app, codeId);
    ImGui::End();
    if (!open) ui.showScriptEditor = false;
}

// ------------------------------------------------------------------ Python buttons on nodes

namespace {
json buttonsOf(const Node* n) {
    auto it = n->ui.find("python_buttons");
    return it != n->ui.end() && it->is_array() ? *it : json::array();
}
bool inputStr(const char* id, std::string& t, bool multi, ImVec2 size = ImVec2(0, 0), ImGuiInputTextFlags fl = 0) {
    fl |= ImGuiInputTextFlags_CallbackResize;
    return multi ? ImGui::InputTextMultiline(id, t.data(), t.capacity() + 1, size, fl, resizeCb, &t)
                 : ImGui::InputText(id, t.data(), t.capacity() + 1, fl, resizeCb, &t);
}
void setButtons(App& app, const std::string& node, json b) {
    app.checkpoint();
    app.edit([node, b](Comp& c) {
        if (Node* m = c.find(node)) {
            if (b.empty()) m->ui.erase("python_buttons");
            else m->ui["python_buttons"] = b;
        }
    });
}
}  // namespace

bool runPythonButton(App& app, const std::string& node, const std::string& label) {
    Node* n = app.node(node);
    if (!n) return false;
    for (auto& b : buttonsOf(n))
        if (b.is_object() && b.value("label", "") == label)
            return ScriptRunner::instance().runCode(app, b.value("code", ""), node + ": " + label, node);
    return false;
}

void drawPythonButtons(App& app, Node* n) {
    const json bs = buttonsOf(n);
    if (bs.empty()) return;
    const bool busy = ScriptRunner::instance().running();
    ImGui::PushID("pybuttons");
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("python");
    ImGui::SameLine(kit::labelWidth());
    float x = ImGui::GetCursorPosX();
    const float right = ImGui::GetContentRegionMax().x;
    int i = 0;
    for (auto& b : bs) {
        if (!b.is_object()) continue;
        const std::string label = b.value("label", "?");
        const float w = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
        if (i > 0) {
            if (x + w > right) {  // (wraps to a new row, under the first button)
                ImGui::NewLine();
                ImGui::SameLine(kit::labelWidth());
                x = ImGui::GetCursorPosX();
            } else {
                ImGui::SameLine();
            }
        }
        ImGui::PushID(i++);
        ImGui::BeginDisabled(busy);
        if (ImGui::Button(label.c_str())) runPythonButton(app, n->name, label);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            std::string code = b.value("code", "");
            if (code.size() > 600) code = code.substr(0, 600) + "\n...";
            ImGui::SetTooltip(busy ? "A script is running: stop it or wait (Scripts > Stop Script)\n\n%s"
                                   : "Runs this Python (welder.this_node() is %s; one undo step):\n\n%s",
                              busy ? code.c_str() : n->name.c_str(), code.c_str());
        }
        x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetStyle().ItemSpacing.x;
        ImGui::PopID();
    }
    ImGui::PopID();
}

void editPythonButtons(App& app, Node* n) {
    json bs = buttonsOf(n);
    ImGui::PushID("pybuttons_edit");
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("python buttons");
    ImGui::SameLine(kit::labelWidth());
    const float labelX = ImGui::GetCursorPosX();
    if (ImGui::SmallButton("+ add")) {
        std::string label = "Button";
        for (int k = 2;; ++k) {
            bool taken = false;
            for (auto& b : bs) taken |= b.is_object() && b.value("label", "") == label;
            if (!taken) break;
            label = "Button " + std::to_string(k);
        }
        bs.push_back({{"label", label}, {"code", "import welder\n\nnode = welder.this_node()\nprint(node.name)\n"}});
        setButtons(app, n->name, bs);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("A button on this node's panel that runs Python (saved with the comp).\n"
                          "welder.this_node() is this node. Scripts add them with node.add_button(label, code).");
    // (the text being typed is kept per node and button until the box is left)
    static std::map<std::string, std::string> buf;
    for (size_t i = 0; i < bs.size(); ++i) {
        if (!bs[i].is_object()) continue;
        ImGui::PushID((int)i);
        const std::string key = n->name + "/" + std::to_string(i);
        for (const char* field : {"label", "code"}) {
            const bool code = field[0] == 'c';
            const std::string cur = bs[i].value(field, "");
            const std::string k = key + field;
            const ImGuiID id = ImGui::GetID(code ? "##code" : "##label");
            if (ImGui::GetActiveID() != id) buf[k] = cur;
            std::string& t = buf[k];
            ImGui::SetCursorPosX(labelX);
            if (!code) {
                ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("remove").x - 24));
                inputStr("##label", t, false);
                const bool done = ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("The button's label");
                ImGui::SameLine();
                if (ImGui::SmallButton("remove")) {
                    bs.erase(i);
                    setButtons(app, n->name, bs);
                    ImGui::PopID();
                    ImGui::PopID();
                    return;
                }
                if (done && !t.empty() && t != cur) {
                    bs[i]["label"] = t;
                    setButtons(app, n->name, bs);
                }
            } else {
                ImGui::PushFont(preferenceFont(app.preferences.value("script_font",std::string("Courier New"))),uiFontPixels(app.preferences.value("script_font_size",10.f),theme().uiScale));
                inputStr("##code", t, true, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 5), ImGuiInputTextFlags_AllowTabInput);
                ImGui::PopFont();
                if (ImGui::IsItemDeactivatedAfterEdit() && t != cur) {
                    bs[i]["code"] = t;
                    setButtons(app, n->name, bs);
                }
            }
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

void drawScriptsMenu(App& app, UiState& ui) {
    if (!ImGui::BeginMenu("Scripts")) return;
    ScriptRunner& r = ScriptRunner::instance();
    if (ImGui::MenuItem("Script Editor", nullptr, ui.showScriptEditor)) {
        if (ui.showScriptEditor) ui.showScriptEditor = false;
        else ui.openScriptEditor();
    }
    if (ImGui::MenuItem("Run Script File...", nullptr, false, !r.running()))
        openFileDialog(ui, "Run a Python script", false, {".py"}, [&app, &ui](const std::string& p) {
            ui.openScriptEditor();  // (its output)
            ScriptRunner::instance().runFile(app, p);
        }, ScriptRunner::scriptDirs().front());
    if (ImGui::MenuItem("Stop Script", nullptr, false, r.running())) r.stop();
    ImGui::Separator();
    ScriptRunner& cb = ScriptRunner::callbacks();
    if (ImGui::MenuItem(cb.running() ? "Restart Callbacks (init.py)" : "Start Callbacks (init.py)")) {
        ui.openScriptEditor();  // (its output)
        cb.restart(app);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Run %s again: the handlers it registers with welder.on() run as the editor's events happen", ScriptRunner::initPath().c_str());
    if (ImGui::MenuItem("Stop Callbacks", nullptr, false, cb.running())) cb.shutdown(app);
    if (ImGui::MenuItem("Edit init.py")) {
        EditorState& s = ed();
        load();
        saveScratch();
        std::ifstream f(ScriptRunner::initPath(), std::ios::binary);
        if (f) s.code.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        else s.code = kInitExample;
        s.file = ScriptRunner::initPath();
        s.dirty = true;
        ui.openScriptEditor();
    }
    // the .py files in the scripts folders, a submenu per subfolder
    bool any = false;
    std::function<void(const fs::path&, int)> list = [&](const fs::path& dir, int depth) {
        std::error_code ec;
        std::vector<fs::path> dirs, files;
        for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const fs::path p = it->path();
            const std::string name = p.filename().string();
            if (name.empty() || name[0] == '.' || name[0] == '_' || name == "init.py") continue;
            std::error_code e2;
            if (it->is_directory(e2) && depth < 3) dirs.push_back(p);
            else if (p.extension() == ".py") files.push_back(p);
        }
        std::sort(dirs.begin(), dirs.end());
        std::sort(files.begin(), files.end());
        for (auto& d : dirs)
            if (ImGui::BeginMenu((d.filename().string() + "##" + d.string()).c_str())) {
                list(d, depth + 1);
                ImGui::EndMenu();
            }
        for (auto& f : files) {
            if (!any) any = true;
            if (ImGui::MenuItem((f.stem().string() + "##" + f.string()).c_str(), nullptr, false, !r.running())) {
                ui.openScriptEditor();
                r.runFile(app, f.string());
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.string().c_str());
        }
    };
    ImGui::Separator();
    for (auto& d : ScriptRunner::scriptDirs()) list(d, 0);
    if (!any) ImGui::TextDisabled("(no scripts yet: put .py files in the scripts folder)");
    ImGui::Separator();
    if (ImGui::MenuItem("Open Scripts Folder")) {
        const std::string d = ScriptRunner::scriptDirs().front();
        std::error_code ec;
        fs::create_directories(d, ec);
        ml::openFolder(d);
    }
    ImGui::EndMenu();
}

}  // namespace strata::ui
