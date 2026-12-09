#include "PanelKit.h"
#include "NumericWheel.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "imgui_internal.h"
#include "Panels.h"

namespace strata::ui::kit {

namespace {

#define kAccent (themeAccent())  // the theme's accent
// colours from the theme (ui/Theme.cpp)
#define kTrack (theme().frame)
#define kHandle (theme().text)
#define kHandleHot (theme().value)
#define kCard (theme().card)
#define kLine (theme().cardBorder)

struct Card {
    ImVec2 start;
    float x1;
    bool split;
};
std::vector<Card> gCards;

// slider position (0-1) <-> value
double toT(double v, double lo, double hi, bool log) {
    if (hi <= lo) return 0;
    double t = (v - lo) / (hi - lo);
    t = std::clamp(t, 0.0, 1.0);
    if (!log) return t;
    if (lo > 0) return std::log(std::max(v, lo) / lo) / std::log(hi / lo);
    return std::sqrt(t);  // zero at the low end: a square curve
}
double fromT(double t, double lo, double hi, bool log) {
    t = std::clamp(t, 0.0, 1.0);
    if (!log) return lo + (hi - lo) * t;
    if (lo > 0) return lo * std::pow(hi / lo, t);
    return lo + (hi - lo) * t * t;
}

}  // namespace

ImU32 accent() { return kAccent; }

static float gLabelWidth = 0;
static bool gReferenceFields = false;
bool setReferenceFields(bool enabled) { bool old=gReferenceFields;gReferenceFields=enabled;return old; }
float setLabelWidth(float width) { float old=gLabelWidth; gLabelWidth=width; return old; }
float labelWidth() { return gLabelWidth > 0 ? gLabelWidth : std::round(ImGui::GetFontSize() * 9.0f); }

void scriptingTooltip(const char* name, const char* access, const char* help, const char* detail) {
    if (!ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None)) return;
    ImGui::PushFont(theme().medium, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, theme().accent);
    ImGui::TextUnformatted(name);
    ImGui::PopStyleColor();
    ImGui::PopFont();

    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 30.0f);
    if (help && *help) ImGui::TextUnformatted(help);
    if (detail && *detail) ImGui::TextUnformatted(detail);
    ImGui::Spacing();
    ImGui::TextDisabled("%s", access);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void rowLabel(const char* text, const char* tip) {
    ImGui::AlignTextToFramePadding();
    const float room = labelWidth() - ImGui::GetCursorPosX() - 6;
    const ImVec2 ts = ImGui::CalcTextSize(text);
    ImGui::PushStyleColor(ImGuiCol_Text, theme().muted);
    if (ts.x <= room && look().labelsRight) {  // against the field (Preferences > Colours)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room - ts.x);
        ImGui::TextUnformatted(text);
    } else if (ts.x <= room) ImGui::TextUnformatted(text);
    else {  // too long for the column: cut with "...", the whole name on hover
        ImVec2 p = ImGui::GetCursorScreenPos();
        p.y += ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), p, ImVec2(p.x + room, p.y + ts.y), p.x + room, text, nullptr, &ts);
        ImGui::Dummy(ImVec2(room, ts.y));
        if (ImGui::IsItemHovered() && !(tip && *tip)) ImGui::SetTooltip("%s", text);
    }
    ImGui::PopStyleColor();
    if (tip && *tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine(labelWidth());
}

void skipLabel() {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("");
    ImGui::SameLine(labelWidth());
}

namespace {
bool gAltClick = false;
}

bool altClickItem() {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) || !ImGui::GetIO().KeyAlt ||
        !ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        return false;
    if (ImGui::IsItemActive()) ImGui::ClearActiveID();  // no drag, no typing: the click is for the key
    gAltClick = true;
    return true;
}

bool takeAltClick() {
    bool r = gAltClick;
    gAltClick = false;
    return r;
}

bool valueField(const char* id, double* v, float width, const char* prefix, bool isInt, double speed, double lo, double hi, double wheelStep) {
    const double before = *v;
    ImGui::SetNextItemWidth(width);
    const bool medium = theme().medium && !gReferenceFields;
    if (medium) ImGui::PushFont(theme().medium, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, theme().value);
    struct Pop {
        bool medium;
        ~Pop() {
            ImGui::PopStyleColor();
            if (medium) ImGui::PopFont();
        }
    } pop{medium};
    // Reference panels use left-aligned, compact numbers. Keep ImGui's normal
    // active text editor and drag behavior; only replace the idle text drawing.
    const bool idleReference = gReferenceFields && !ImGui::TempInputIsActive(ImGui::GetID(id));
    if(idleReference)ImGui::PushStyleColor(ImGuiCol_Text,IM_COL32(0,0,0,0));
    bool changed;
    // Shift: 10x finer drags (ImGui's own Shift-faster / Alt-slower are off: Alt+click keys the knob)
    const ImGuiSliderFlags fl = ImGuiSliderFlags_NoRoundToFormat | ImGuiSliderFlags_NoSpeedTweaks;
    if (ImGui::GetIO().KeyShift) speed *= 0.1;
    if (isInt) {
        int iv = (int)std::lround(*v);
        int ilo = (int)lo, ihi = (int)hi;
        changed = ImGui::DragScalar(id, ImGuiDataType_S32, &iv, (float)std::max(0.05, speed), hi > lo ? &ilo : nullptr,
                                    hi > lo ? &ihi : nullptr, "%d", fl);
        if (changed) *v = iv;
    } else {
        // two decimals when they say it exactly (1.00, 0.50), otherwise the significant digits (0.0035, 12345.6)
        const double a = std::fabs(*v);
        const bool whole = a >= 10 && a < 1e7 && *v == std::round(*v);  // 1350, not 1350.00
        const bool twoDp = a < 1e5 && std::fabs(*v * 100 - std::round(*v * 100)) < 1e-7;
        changed = ImGui::DragScalar(id, ImGuiDataType_Double, v, (float)speed, nullptr, nullptr, gReferenceFields ? "%.15g" : whole ? "%.0f" : twoDp ? "%.2f" : "%.15g", fl);
    }
    if(idleReference)ImGui::PopStyleColor();
    if (ImGui::IsItemHovered() && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
        // Claim the wheel for this field so the Properties bin stays still.
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const auto& io=ImGui::GetIO();
        if(io.MouseWheel!=0 && !io.KeyAlt) {
            double step=isInt?1.:wheelStep;
            if(io.KeyShift)step*=.1;
            if(io.KeyCtrl)step*=10.;
            if(isInt)step=std::max(1.,step);
            static std::map<ImGuiID, NumericWheel> wheels;
            double next=wheels[ImGui::GetItemID()].advance(*v, io.MouseWheel, step,
                isInt || (wheelStep>=1. && !io.KeyShift), ImGui::GetTime());
            if(isInt){next=std::round(next);if(hi>lo)next=std::clamp(next,lo,hi);}
            if(std::isfinite(next) && next!=*v){
                *v=next;changed=true;ImGui::MarkItemEdited(ImGui::GetItemID());
                // Keep a selected text field in sync instead of restoring its old
                // editing buffer on the next frame after a wheel adjustment.
                if(auto* input=ImGui::GetInputTextState(ImGui::GetItemID()))input->ReloadUserBufAndSelectAll();
            }
        }
    }
    if(gReferenceFields && !ImGui::TempInputIsActive(ImGui::GetID(id))) {
        char text[48];std::snprintf(text,sizeof text,isInt?"%.0f":"%.15g",*v);
        const ImVec2 p=ImGui::GetItemRectMin();
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(p, ImGui::GetItemRectMax(), true);
        draw->AddText(ImVec2(p.x+(prefix&&*prefix?22:4),p.y+ImGui::GetStyle().FramePadding.y),theme().value,text);
        draw->PopClipRect();
    }
    if (altClickItem()) {  // Alt+click: a keyframe, not an edit
        *v = before;
        changed = false;
    }
    // Shift+Up / Shift+Down over (or typing in) the field: a step up / down
    {
        const ImGuiIO& io = ImGui::GetIO();
        const int dir = !io.KeyShift || io.KeyCtrl || io.KeyAlt ? 0
                        : ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? 1 : ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? -1 : 0;
        if (dir && (ImGui::IsItemHovered() || ImGui::IsItemActive())) {
            const double sp = std::max(1e-6, speed * 10.0 * 20.0);  // (speed was cut 10x for the Shift above)
            const double step = isInt ? 1.0 : std::pow(10.0, std::floor(std::log10(sp)));
            double nv = std::round((*v + dir * step) / step) * step;
            if (hi > lo) nv = std::clamp(nv, lo, hi);
            if (ImGui::IsItemActive()) ImGui::ClearActiveID();
            if (nv != *v) {
                *v = nv;
                changed = true;
            }
        }
    }
    if (prefix && *prefix && (gReferenceFields ? !ImGui::TempInputIsActive(ImGui::GetID(id)) : !ImGui::IsItemActive())) {
        ImVec2 a = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + ImGui::GetStyle().FramePadding.x + 2, a.y + ImGui::GetStyle().FramePadding.y),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), prefix);
    }
    return changed;
}

// Measured reference rail: 1 px dark / light / dark groove, square-root
// tick spacing, a five-pixel thumb, and numbers anchored at their tick.
static void referenceRail(ImVec2 p,float width,float height,double t,
                          const std::vector<std::pair<double,bool>>& ticks,
                          const std::vector<std::pair<double,double>>& labels) {
    ImDrawList* d=ImGui::GetWindowDrawList();
    const float left=std::floor(p.x),right=left+std::max(1.f,width-6),y=std::floor(p.y)+11;
    d->AddRectFilled(ImVec2(left,p.y),ImVec2(left+width,p.y+height+3),IM_COL32(50,50,50,255));
    auto xAt=[&](double position){return std::floor(left+(right-left)*(float)std::clamp(position,0.0,1.0));};
    for(auto [position,major]:ticks) {
        const float x=xAt(position);
        d->AddRectFilled(ImVec2(x,y-(major?8:5)),ImVec2(x+1,y),IM_COL32(33,33,33,255));
    }
    for(int row=0;row<3;++row)
        d->AddRectFilled(ImVec2(left,y+row),ImVec2(right+1,y+row+1),row==1?IM_COL32(75,75,75,255):IM_COL32(0,0,0,255));
    d->AddRectFilled(ImVec2(left+width-2,y-8),ImVec2(left+width-1,y+12),IM_COL32(33,33,33,255));
    float lastRight=-1e9f;
    for(auto [value,position]:labels) {
        char text[24];std::snprintf(text,sizeof text,"%.3g",std::fabs(value)<1e-9?0:value);
        const float w=ImGui::GetFont()->CalcTextSizeA(9,FLT_MAX,0,text).x;
        const float x=std::min(xAt(position),left+width-w);
        if(x>=lastRight+2){d->AddText(ImGui::GetFont(),9,ImVec2(x,y+3),IM_COL32(0,0,0,255),text);lastRight=x+w;}
    }
    const float x=xAt(t);
    d->AddRectFilled(ImVec2(x-2,y-5),ImVec2(x+3,y+5),IM_COL32(25,25,25,255));
    d->AddRectFilled(ImVec2(x-1,y-4),ImVec2(x+2,y+4),IM_COL32(98,82,39,255));
}

static double signedRoot(double value) {return std::copysign(std::sqrt(std::fabs(value)),value);}

static void gradingRail(ImVec2 p,float width,float height,double value,bool zero,bool gamma,double maximum) {
    auto position=[&](double v){return zero?.5+.5*signedRoot(v):gamma?std::log(std::max(v,.2)/.2)/std::log(25.0):std::sqrt(std::max(0.0,v)/maximum);};
    std::vector<std::pair<double,bool>> ticks;
    std::vector<std::pair<double,double>> labels;
    if(zero) {
        for(double sign:{-1.,1.}) {
            for(double v:{.001,.01,.02,.04,.06,.08,.1,.2,.3,.4,.5,.6,.7,.8,.9,1.})ticks.emplace_back(position(sign*v),v==.01||v==.1||v==1.);
        }
        ticks.emplace_back(.5,true);
        for(double v:{-1.,-.7,-.4,-.1,0.,.1,.4,.7,1.})labels.emplace_back(v,position(v));
    } else if(gamma) {
        for(double v:{.2,.3,.4,.5,.6,.7,.8,.9,1.,1.2,1.4,1.6,1.8,2.,2.5,3.,3.5,4.,4.5,5.})ticks.emplace_back(position(v),v==.2||v==.5||v==1.||v==2.||v==5.);
        for(double v:{.2,.3,.5,.7,1.,2.,3.,4.,5.})labels.emplace_back(v,position(v));
    } else {
        for(double v:{0.,.001,.01,.02,.04,.06,.08,.1,.2,.3,.4,.5,.6,.7,.8,.9,1.,1.2,1.4,1.6,1.8,2.,2.2,2.4,2.6,2.8,3.,3.2,3.4,3.6,3.8,4.})if(v<=maximum)ticks.emplace_back(position(v),v==0||v==.01||v==.1||v==1||v==maximum);
        for(double v:{0.,.1,.4,.7,1.,2.,3.,4.})if(v<=maximum)labels.emplace_back(v,position(v));
    }
    referenceRail(p,width,height,position(value),ticks,labels);
}

bool tickSlider(const char* id, double* v, double lo, double hi, float width, bool log, bool isInt) {
    const float h = ImGui::GetFrameHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(std::max(20.0f, width), h));
    altClickItem();  // Alt+click: a keyframe, the value stays
    const bool hot = ImGui::IsItemHovered(), active = ImGui::IsItemActive() && !ImGui::GetIO().KeyAlt;
    const float hw = std::round(h * 0.42f);   // handle width
    const float x0 = gReferenceFields?p.x:p.x + hw * 0.5f + 2, x1 = gReferenceFields?p.x+width-6:p.x + width - hw * 0.5f - 2;
    bool changed = false;
    if (active && x1 > x0) {
        double t = (ImGui::GetIO().MousePos.x - x0) / (x1 - x0);
        double nv = fromT(t, lo, hi, log);
        if (isInt) nv = std::round(nv);
        if (nv != *v) {
            *v = nv;
            changed = true;
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if(gReferenceFields && lo==0 && hi==1) {
        std::vector<std::pair<double,bool>> ticks;std::vector<std::pair<double,double>> labels;
        for(int i=0;i<=50;++i)ticks.emplace_back(i/50.,i%5==0);
        for(int i=0;i<=10;++i)labels.emplace_back(i/10.,i/10.);
        referenceRail(p,width,h,*v,ticks,labels);
        if(active)ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        return changed;
    }
    if(gReferenceFields) {
        std::vector<std::pair<double,bool>> ticks;std::vector<std::pair<double,double>> labels;
        for(int i=0;i<=60;++i)ticks.emplace_back(i/60.,i%10==0);
        if (log && lo == 0 && hi == 100) {
            ticks.clear();
            for (double v : {0., .1, .2, .3, .4, .6, .8, 1., 2., 3., 4., 6., 8., 10., 20., 30., 40., 50., 60., 70., 80., 90., 100.}) {
                ticks.emplace_back(toT(v, lo, hi, log), true);
                labels.emplace_back(v, toT(v, lo, hi, log));
            }
        } else if(log && lo>0) {
            ticks.clear();
            for(double v=.1;v<=10.001;v+=v<1?.02:.2)ticks.emplace_back(toT(v,lo,hi,log),false);
            for(double v:{.1,.2,.3,.4,.6,.8,1.,2.,3.,4.,6.,8.,10.})labels.emplace_back(v,toT(v,lo,hi,log));
        } else {
            const int divisions=lo==-180?8:lo==0 && hi==120?12:10;
            for(int i=0;i<=divisions;++i){double v=lo+(hi-lo)*i/divisions;labels.emplace_back(v,toT(v,lo,hi,log));}
        }
        referenceRail(p,width,h,toT(*v,lo,hi,log),ticks,labels);
        if(active)ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        return changed;
    }
    const float ty = std::round(p.y + h * 0.5f);  // track centre
    const float th = std::max(2.0f, std::round(h * 0.09f));  // half the track's thickness
    dl->AddRectFilled(ImVec2(x0 - 2, ty - th), ImVec2(x1 + 2, ty + th), kTrack, th * theme().rounding);
    const double t = toT(*v, lo, hi, log);
    const float hx = x0 + (float)t * (x1 - x0);
    // the fill: from the low end, or from zero when the range spans it
    const float zx = lo < 0 && hi > 0 ? x0 + (float)toT(0, lo, hi, log) * (x1 - x0) : x0 - 2;
    if (std::fabs(hx - zx) > 0.5f)
        dl->AddRectFilled(ImVec2(std::min(zx, hx), ty - th), ImVec2(std::max(zx, hx), ty + th), active || hot ? kAccent : themeAccent(200),
                          th * theme().rounding);
    const float r = std::round(h * 0.27f);
    if (theme().rounding <= 0) {  // square corners: a small upright block
        const float hw2 = std::max(2.0f, std::round(r * 0.55f));
        dl->AddRectFilled(ImVec2(hx - hw2 - 1, ty - r - 1), ImVec2(hx + hw2 + 1, ty + r + 1), IM_COL32(0, 0, 0, 160));
        dl->AddRectFilled(ImVec2(hx - hw2, ty - r), ImVec2(hx + hw2, ty + r), active ? kAccent : hot ? kHandleHot : kHandle);
    } else {
        dl->AddCircleFilled(ImVec2(hx, ty), r + 1, IM_COL32(0, 0, 0, 90), 20);  // a soft edge
        dl->AddCircleFilled(ImVec2(hx, ty), r, active ? kAccent : hot ? kHandleHot : kHandle, 20);
    }
    if (active) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    return changed;
}

bool colorCorrectSlider(const char* id,double* value,double neutral,double extent,float width) {
    const ImVec2 p=ImGui::GetCursorScreenPos();const float h=ImGui::GetFrameHeight();width=std::max(30.f,width);
    ImGui::InvisibleButton(id,ImVec2(width,h));altClickItem();
    const bool active=ImGui::IsItemActive()&&!ImGui::GetIO().KeyAlt;
    const bool zero=neutral==0,gamma=!zero&&extent>3.5;
    const double maximum=neutral+extent;
    bool changed=false;
    if(active) {
        double t=(ImGui::GetIO().MousePos.x-p.x)/std::max(1.f,width-6);
        double next=zero?std::copysign(std::pow(2*t-1,2),2*t-1):gamma?(t<0?.2+t*4.8:.2*std::pow(25.,t)):std::copysign(maximum*t*t,t);
        next=std::clamp(next,neutral-extent,maximum);
        if(std::fabs(t-.5)*width<2||ImGui::IsMouseDoubleClicked(0))next=neutral;
        if(next!=*value){*value=next;changed=true;}
    }
    gradingRail(p,width,h,*value,zero,gamma,maximum);
    if(active)ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("%.4g; double-click resets to %.3g",*value,neutral);
    return changed;
}

bool gradeSlider(const char* id,double* value,double neutral,bool gamma,float width) {
    const ImVec2 p=ImGui::GetCursorScreenPos();const float h=ImGui::GetFrameHeight();width=std::max(30.f,width);
    ImGui::InvisibleButton(id,ImVec2(width,h));altClickItem();
    const bool active=ImGui::IsItemActive()&&!ImGui::GetIO().KeyAlt;
    bool changed=false;
    if(active) {
        const double t=std::clamp((double)(ImGui::GetIO().MousePos.x-p.x)/std::max(1.f,width-6),0.,1.);
        double next=neutral==0?std::copysign(std::pow(2*t-1,2),2*t-1):gamma?.2*std::pow(25.,t):4*t*t;
        if(std::fabs(t-.5)*width<2||ImGui::IsMouseDoubleClicked(0))next=neutral;
        if(next!=*value){*value=next;changed=true;}
    }
    gradingRail(p,width,h,*value,neutral==0,gamma,4);
    if(active)ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("%.4g; double-click resets to %.3g",*value,neutral);
    return changed;
}

bool checkbox(const char* label, bool* v, const char* tip) {
    ImGui::PushID(label);
    const float h = ImGui::GetFrameHeight(), box = std::round(h * 0.78f);
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float tw = end > label ? ImGui::CalcTextSize(label, end).x + 6 : 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##cb", ImVec2(box + tw + 2, h));
    if (clicked) *v = !*v;
    const bool hot = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a(p.x, p.y + (h - box) * 0.5f), b(a.x + box, a.y + box);
    dl->AddRectFilled(a, b, hot ? ImGui::GetColorU32(ImGuiCol_FrameBgHovered) : ImGui::GetColorU32(ImGuiCol_FrameBg), 4 * theme().rounding);
    if (theme().rounding <= 0) dl->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Border));
    if (*v) {  // the accent tick
        const float s = box;
        ImVec2 q[3] = {ImVec2(a.x + s * 0.22f, a.y + s * 0.52f), ImVec2(a.x + s * 0.42f, a.y + s * 0.72f),
                       ImVec2(a.x + s * 0.78f, a.y + s * 0.3f)};
        if(gLabelWidth>0){const float m=s*.24f;const ImU32 c=ImGui::GetColorU32(ImGuiCol_Text);dl->AddLine(ImVec2(a.x+m,a.y+m),ImVec2(b.x-m,b.y-m),c,1.5f);dl->AddLine(ImVec2(b.x-m,a.y+m),ImVec2(a.x+m,b.y-m),c,1.5f);}
        else dl->AddPolyline(q, 3, kAccent, 0, std::max(1.8f, s * 0.13f));
    }
    if (end > label) {
        ImU32 col = *v && gLabelWidth<=0 ? kAccent : ImGui::GetColorU32(ImGuiCol_Text);
        if (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        dl->AddText(ImVec2(b.x + 6, p.y + ImGui::GetStyle().FramePadding.y), col, label, end);
    }
    if (tip && *tip && hot) ImGui::SetTooltip("%s", tip);
    ImGui::PopID();
    return clicked;
}

bool beginComboFlat(const char* id, const char* preview, int flags) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    bool open = ImGui::BeginCombo(id, preview, flags);
    ImGui::PopStyleColor(2);
    return open;
}

bool beginCombo(const char* id, const char* preview, float width, int flags) {
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    bool open = ImGui::BeginCombo(id, preview, flags);
    ImGui::PopStyleColor(2);
    return open;
}

bool iconButton(const char* id, Icon icon, bool on, const char* tip) {
    const float h = ImGui::GetFrameHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool r = ImGui::InvisibleButton(id, ImVec2(h, h));
    const bool hot = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = on || hot ? kAccent : theme().icon;
    const ImVec2 c(p.x + h * 0.5f, p.y + h * 0.5f);
    const float s = h * 0.5f, t = std::max(1.5f, h * 0.075f);
    switch (icon) {
        case Icon::Chain:
        case Icon::ChainBroken: {  // two links
            const float lw = s * 0.62f, lh = s * 0.42f;
            const float gap = icon == Icon::ChainBroken ? s * 0.18f : 0;
            dl->AddRect(ImVec2(c.x - lw - gap, c.y - lh * 0.5f), ImVec2(c.x + lw * 0.15f - gap, c.y + lh * 0.5f), col, lh * 0.5f, 0, t);
            dl->AddRect(ImVec2(c.x - lw * 0.15f + gap, c.y - lh * 0.5f), ImVec2(c.x + lw + gap, c.y + lh * 0.5f), col, lh * 0.5f, 0, t);
            break;
        }
        case Icon::Eyedropper: {  // a pipette, tip at the lower left
            ImVec2 tip(c.x - s * 0.7f, c.y + s * 0.7f), top(c.x + s * 0.35f, c.y - s * 0.35f);
            dl->AddLine(tip, top, col, t * 1.6f);
            dl->AddCircleFilled(ImVec2(c.x + s * 0.48f, c.y - s * 0.48f), s * 0.3f, col, 12);
            dl->AddLine(ImVec2(c.x + s * 0.05f, c.y - s * 0.6f), ImVec2(c.x + s * 0.6f, c.y - s * 0.05f), col, t * 1.4f);
            break;
        }
        case Icon::ColorWheel: {
            const float radius = s * 0.62f;
            if (hot || on) dl->AddCircle(c, radius + t * 1.5f, col, 24, t);
            constexpr int segments = 12;
            constexpr float turn = 6.2831853f;
            for (int i = 0; i < segments; ++i) {
                float r, g, b;
                ImGui::ColorConvertHSVtoRGB(static_cast<float>(i) / segments, 0.85f, 1.0f, r, g, b);
                dl->PathArcTo(c, radius, turn * i / segments, turn * (i + 1) / segments, 3);
                dl->PathStroke(ImGui::GetColorU32(ImVec4(r, g, b, 1.0f)), 0, t * 1.5f);
            }
            break;
        }
        case Icon::Crosshair:
            dl->AddCircle(c, s * 0.5f, col, 20, t);
            dl->AddLine(ImVec2(c.x - s * 0.8f, c.y), ImVec2(c.x - s * 0.25f, c.y), col, t);
            dl->AddLine(ImVec2(c.x + s * 0.25f, c.y), ImVec2(c.x + s * 0.8f, c.y), col, t);
            dl->AddLine(ImVec2(c.x, c.y - s * 0.8f), ImVec2(c.x, c.y - s * 0.25f), col, t);
            dl->AddLine(ImVec2(c.x, c.y + s * 0.25f), ImVec2(c.x, c.y + s * 0.8f), col, t);
            break;
    }
    if (tip && *tip && hot) ImGui::SetTooltip("%s", tip);
    return r;
}

bool beginCard(const char* id, const char* title) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    ImGui::Spacing();
    Card cd;
    cd.start = ImGui::GetCursorScreenPos();
    cd.start.x -= 2;
    cd.x1 = cd.start.x + ImGui::GetContentRegionAvail().x + 2;
    cd.split = w->DrawList->_Splitter._Count <= 1;  // cards don't nest; draw lists may already be split by tables
    if (cd.split) {
        w->DrawList->ChannelsSplit(2);
        w->DrawList->ChannelsSetCurrent(1);
    }
    gCards.push_back(cd);
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::Indent(10);
    bool open = true;
    if (title && *title) {
        ImGuiStorage* st = ImGui::GetStateStorage();
        ImGuiID sid = ImGui::GetID(id);
        open = st->GetBool(sid, true);
        std::string t = title;
        for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch);
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetFrameHeight();
        ImGui::PushID(id);
        if (ImGui::InvisibleButton("##hdr", ImVec2(std::max(40.0f, ImGui::GetContentRegionAvail().x - 10), h))) {
            open = !open;
            st->SetBool(sid, open);
        }
        const bool hot = ImGui::IsItemHovered();
        ImGui::PopID();
        ImDrawList* dl = w->DrawList;
        const ImU32 col = hot ? theme().text : theme().muted;
        const float a = h * 0.14f;
        ImVec2 c(p.x + a + 1, p.y + h * 0.5f);
        if (open) dl->AddTriangleFilled(ImVec2(c.x - a, c.y - a * 0.6f), ImVec2(c.x + a, c.y - a * 0.6f), ImVec2(c.x, c.y + a * 0.7f), col);
        else dl->AddTriangleFilled(ImVec2(c.x - a * 0.6f, c.y - a), ImVec2(c.x - a * 0.6f, c.y + a), ImVec2(c.x + a * 0.7f, c.y), col);
        ImFont* f = theme().small ? theme().small : ImGui::GetFont();
        const float fs = theme().small ? f->LegacySize : ImGui::GetFontSize();
        dl->AddText(f, fs, ImVec2(p.x + a * 2 + 8, p.y + (h - fs) * 0.5f), col, t.c_str());
    }
    return open;
}

void endCard() {
    if (gCards.empty()) return;
    Card cd = gCards.back();
    gCards.pop_back();
    ImGui::Unindent(10);
    ImGui::Dummy(ImVec2(0, 2));
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    const float y1 = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y + 4;
    if (cd.split) {
        w->DrawList->ChannelsSetCurrent(0);
        w->DrawList->AddRectFilled(cd.start, ImVec2(cd.x1, y1), kCard, 8 * theme().rounding);
        if (theme().rounding <= 0) w->DrawList->AddRect(cd.start, ImVec2(cd.x1, y1), kLine);  // flat: a 1 px box
        w->DrawList->ChannelsMerge();
    } else  // the draw list is already split (a table): an outline instead of a fill behind
        w->DrawList->AddRect(cd.start, ImVec2(cd.x1, y1), kLine, 8 * theme().rounding);
    ImGui::Dummy(ImVec2(0, 4));
}

bool inCard() { return !gCards.empty(); }

void dialogButtons(std::initializer_list<const char*> labels, float minWidth) {
    if (!look().buttonsRight) return;
    const ImGuiStyle& st = ImGui::GetStyle();
    float w = 0;
    int n = 0;
    for (const char* l : labels) {
        const char* end = ImGui::FindRenderedTextEnd(l);
        w += std::max(minWidth, ImGui::CalcTextSize(l, end).x + st.FramePadding.x * 2);
        ++n;
    }
    w += st.ItemSpacing.x * std::max(0, n - 1);
    const float right = ImGui::GetWindowContentRegionMax().x;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - w));
}

void separator() {
    ImGui::Dummy(ImVec2(0, 2));
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float x1 = p.x + ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 0.5f), ImVec2(x1, p.y + 0.5f), kLine, 1);
    ImGui::Dummy(ImVec2(0, 4));
}

}  // namespace strata::ui::kit

namespace strata::ui::kit {
bool textMenu(std::string& text) {
    // The field's selection, kept from the moment of the right-click: opening the menu takes the
    // keyboard from the field (which then applies what was typed), but its text state stays.
    static ImGuiID menuFor = 0;
    static int selA = 0, selB = 0;
    const ImGuiID id = ImGui::GetItemID();
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        selA = selB = (int)text.size();
        if (ImGuiInputTextState* st = ImGui::GetInputTextState(id); st && st->ID == id) {
            if (st->HasSelection()) {
                selA = std::min(st->GetSelectionStart(), st->GetSelectionEnd());
                selB = std::max(st->GetSelectionStart(), st->GetSelectionEnd());
            } else {
                selA = selB = st->GetCursorPos();
            }
        }
        menuFor = id;
        ImGui::OpenPopup("##textmenu");
    }
    bool changed = false;
    if (menuFor == id && ImGui::BeginPopup("##textmenu")) {
        selA = std::clamp(selA, 0, (int)text.size());
        selB = std::clamp(selB, selA, (int)text.size());
        const bool sel = selB > selA;
        if (ImGui::MenuItem("Cut", "Ctrl+X", false, sel)) {
            ImGui::SetClipboardText(text.substr(selA, selB - selA).c_str());
            text.erase(selA, selB - selA);
            changed = true;
        }
        if (ImGui::MenuItem("Copy", "Ctrl+C", false, sel)) ImGui::SetClipboardText(text.substr(selA, selB - selA).c_str());
        const char* clip = ImGui::GetClipboardText();
        if (ImGui::MenuItem("Paste", "Ctrl+V", false, clip && *clip)) {
            text.replace(selA, selB - selA, clip);
            changed = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Copy all", nullptr, false, !text.empty())) ImGui::SetClipboardText(text.c_str());
        if (ImGui::MenuItem("Clear", nullptr, false, !text.empty())) {
            text.clear();
            changed = true;
        }
        ImGui::EndPopup();
    }
    return changed;
}
}  // namespace strata::ui::kit
