// ui.cpp - the interface: sidebar, top bar and the Customize page.
#include "ui.h"
#include "common.h"
#include "updates.h"
#include "meta_file.h"
#include "../../driver/redone/src/data_path.h"
#include <fstream>
#include "../../driver/redone/src/battery.h"
#include "glass/glass.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

extern ImFont* g_font_semibold;

namespace {

constexpr float kCardInset = 46.0f;
float g_lay_dpi = 1.0f;

float Lay(float v) { return v * g_lay_dpi; }

bool BitToggle(int& field, const char* label) {
    bool b = field != 0;
    if (Glass::Toggle(label, &b)) { field = b ? 1 : 0; return true; }
    return false;
}
bool BitRowToggle(int& field, Glass::Icon ic, ImU32 tile, const char* label) {
    bool b = field != 0;
    if (Glass::RowToggle(ic, tile, label, &b)) { field = b ? 1 : 0; return true; }
    return false;
}

void Caption(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, Glass::InkSoftColor());
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void PanelSlider(const char* label, float* v, float lo, float hi, const char* fmt) {
    ImGui::SetNextItemWidth(220.0f * g_lay_dpi);
    Glass::Slider(label, v, lo, hi, fmt);
}
bool ContainsInsensitive(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
        [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); });
    return it != hay.end();
}

// Settings panel that hides itself when the search text matches neither its
// title nor any of its controls. Call Glass::EndPanel() only when this returns true.
bool Section(AppState& app, const char* title, const char* controls) {
    const std::string find = app.search;
    if (!ContainsInsensitive(title, find) && !ContainsInsensitive(controls, find)) return false;
    ++app.shown_sections;
    Glass::BeginPanel(title);
    return true;
}

const float kAccent16[16][3] = {
    {0.02f, 0.48f, 1.0f},  {0.20f, 0.78f, 0.35f}, {1.0f, 0.58f, 0.0f},  {1.0f, 0.27f, 0.23f},
    {0.69f, 0.32f, 0.87f}, {1.0f, 0.18f, 0.33f},  {0.35f, 0.34f, 0.84f}, {0.0f, 0.78f, 0.75f},
    {1.0f, 0.80f, 0.0f},   {0.56f, 0.79f, 0.98f}, {0.99f, 0.45f, 0.52f}, {0.40f, 0.47f, 0.55f},
    {0.30f, 0.85f, 0.39f}, {0.58f, 0.44f, 0.86f}, {0.0f, 0.60f, 0.55f},  {0.93f, 0.31f, 0.59f},
};

float g_custom_rgb[3] = { 0.02f, 0.48f, 1.0f };

void ApplyLookPreset(GlassConfig& g, int which) {
    float blur = 0.5f, opacity = 0.3f, sat = 1.3f, refr = 5.0f, chroma = 0.55f, edge = 0.0f, shadow = 0.0f;
    float lens = 0.0f, glow = 0.0f;
    switch (which) {
        case 0: blur = 0.3f; opacity = 0.2f; sat = 1.18f; refr = 3.0f; chroma = 0.1f; break;
        case 1: blur = 0.5f; opacity = 0.3f; sat = 1.3f;  refr = 5.0f; chroma = 0.55f; break;
        case 2: blur = 0.46f; opacity = 0.28f; sat = 1.25f; refr = 4.0f; chroma = 0.1f; shadow = 0.1f; break;
        case 3: blur = 0.45f; opacity = 0.3f;  sat = 1.45f; refr = 6.0f; chroma = 0.64f; edge = 0.05f; lens = 0.3f; glow = 0.3f; break;
        case 4: blur = 0.58f; opacity = 0.5f;  sat = 1.17f; refr = 3.5f; chroma = 0.26f; shadow = 0.1f; lens = 0.45f; break;
        default: break;
    }
    g.material_blur = blur;
    g.material_opacity = opacity;
    g.material_saturation = sat;
    g.material_refraction = refr;
    g.material_chroma = chroma;
    g.material_edge = edge;
    g.material_shadow = shadow;
    g.edge_lens_amount = lens;
    g.edge_glow_weight = glow;
}

// Dark and light version of each simple background.
struct Shade { float dark[3], light[3]; };
const Shade kBackgrounds[8] = {
    { {0.080f, 0.086f, 0.102f}, {0.930f, 0.937f, 0.950f} },   // graphite
    { {0.040f, 0.043f, 0.050f}, {0.985f, 0.985f, 0.990f} },   // black / white
    { {0.050f, 0.075f, 0.150f}, {0.875f, 0.910f, 0.975f} },   // navy
    { {0.040f, 0.110f, 0.115f}, {0.860f, 0.945f, 0.940f} },   // teal
    { {0.055f, 0.110f, 0.070f}, {0.880f, 0.945f, 0.890f} },   // green
    { {0.105f, 0.065f, 0.145f}, {0.930f, 0.890f, 0.970f} },   // plum
    { {0.140f, 0.055f, 0.075f}, {0.975f, 0.890f, 0.900f} },   // wine
    { {0.125f, 0.090f, 0.060f}, {0.965f, 0.930f, 0.880f} },   // coffee
};

int BackgroundSwatches(int current, bool light) {
    const float sz = Lay(30.0f), step = Lay(40.0f);
    const ImVec2 base = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 8; ++i) {
        const ImVec2 cur(base.x + i * step, base.y);
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(cur);
        ImGui::InvisibleButton("##bg", ImVec2(sz, sz));
        const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivated() && hov) current = i;
        Glass::Spring& sc = Glass::g->springs().Get((uint32_t)ImGui::GetID("##bg"), 1, Glass::SpringStyle::Bouncy, 1.0f);
        sc.target = act ? 0.8f : (hov ? 1.25f : 1.0f);
        sc.Tick(Glass::AnimDt());
        const float s = std::max(0.8f, std::min(1.25f, sc.x));
        const ImVec2 c(cur.x + sz * 0.5f, cur.y + sz * 0.5f);
        // Dark choices are drawn a little brighter than they are used, so they can be told apart.
        const float* rgb = light ? kBackgrounds[i].light : kBackgrounds[i].dark;
        const float k = light ? 1.0f : 2.2f;
        dl->AddCircleFilled(c, sz * 0.46f * s, ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0] * k, rgb[1] * k, rgb[2] * k, 1.0f)), 32);
        dl->AddCircle(c, sz * 0.48f * s, light ? IM_COL32(0, 0, 0, 60) : IM_COL32(255, 255, 255, 60), 32, 1.0f);
        if (i == current) {
            dl->AddCircle(c, sz * 0.5f * s, Glass::InkColor(), 32, 2.0f * g_lay_dpi);
            Glass::DrawIcon(dl, Glass::Icon::Check, c, sz * 0.55f * s, Glass::InkColor(), 2.4f);
        }
        ImGui::PopID();
    }
    return current;
}

// Everything that only matters for the glass look.
void RenderGlassSettings(AppState& app) {
    GlassConfig& g = app.glass;

    // LOOK PRESETS
    if (Section(app, "LOOK PRESETS", "Subtle Default Frost Vivid Deep")) {
    Caption("Quick looks. They only change how the glass looks.");
    ImGui::Dummy(ImVec2(0, 4.0f * g_lay_dpi));
    {
        struct P { const char* name; int idx; };
        const P ps[5] = { {"Subtle",0}, {"Default",1}, {"Frost",2}, {"Vivid",3}, {"Deep",4} };
        for (int i = 0; i < 5; ++i) {
            if (i) ImGui::SameLine(0.0f, 8.0f * g_lay_dpi);
            if (Glass::Button(ps[i].name, false)) ApplyLookPreset(g, ps[i].idx);
        }
    }
    Glass::EndPanel(); }

    // MATERIAL
    if (Section(app, "MATERIAL", "Blur Opacity Saturation Refraction Dispersion Edge Light Shadow Liquidity Popup Blur Smooth Refraction")) {
    PanelSlider("Blur", &g.material_blur, 0.0f, 1.0f, "%.2f");
    PanelSlider("Opacity", &g.material_opacity, 0.0f, 1.0f, "%.2f");
    PanelSlider("Saturation", &g.material_saturation, 0.0f, 4.0f, "%.2f");
    PanelSlider("Refraction", &g.material_refraction, 0.0f, 120.0f, "%.0f");
    PanelSlider("Dispersion", &g.material_chroma, 0.0f, 30.0f, "%.1f");
    PanelSlider("Edge Light", &g.material_edge, 0.0f, 3.0f, "%.2f");
    PanelSlider("Shadow", &g.material_shadow, 0.0f, 1.0f, "%.2f");
    PanelSlider("Liquidity", &g.material_flow, 0.0f, 24.0f, "%.1f");
    PanelSlider("Popup Blur", &g.popup_blur, 0.0f, 1.0f, "%.2f");
    BitToggle(g.edge_smooth_refraction, "Smooth Refraction");
    Caption("creamier, gradual lensing at the rim (softer falloff + extra blur)");
    Glass::EndPanel(); }

    // GLASS EDGE
    if (Section(app, "GLASS EDGE", "Rim Falloff Bevel Width Rim Lip Glint Sharpness Glint Strength Top-Left Rim Bottom-Right Rim Edge Color Pop Top-Left Spread Bottom-Right Spread Panel Rim Location Panel Rim Reach Panel Rim Smooth Remove TR/BL Shadow TR/BL Fill Amount")) {
    PanelSlider("Rim Falloff", &g.edge_fresnel_exp, 0.5f, 8.0f, "%.2f");
    PanelSlider("Bevel Width", &g.edge_bevel_scale, 0.1f, 1.0f, "%.2f");
    PanelSlider("Rim Lip", &g.edge_lip, 0.0f, 1.0f, "%.2f");
    PanelSlider("Glint Sharpness", &g.edge_specular_exp, 4.0f, 200.0f, "%.0f");
    PanelSlider("Glint Strength", &g.edge_specular_amt, 0.0f, 4.0f, "%.2f");
    PanelSlider("Top-Left Rim", &g.edge_front_amt, 0.0f, 4.0f, "%.2f");
    PanelSlider("Bottom-Right Rim", &g.edge_back_amt, 0.0f, 4.0f, "%.2f");
    PanelSlider("Edge Color Pop", &g.edge_sat_pop, 0.0f, 4.0f, "%.2f");
    PanelSlider("Top-Left Spread", &g.edge_front_spread, 30.0f, 500.0f, "%.0f%%");
    PanelSlider("Bottom-Right Spread", &g.edge_back_spread, 30.0f, 500.0f, "%.0f%%");
    Caption("each side stretches independently; higher = wraps further to the sides");
    PanelSlider("Panel Rim Location", &g.edge_panel_rim_angle, 0.0f, 360.0f, "%.0f\xC2\xB0");
    PanelSlider("Panel Rim Reach", &g.edge_panel_br_spread, 30.0f, 500.0f, "%.0f%%");
    PanelSlider("Panel Rim Smooth", &g.edge_panel_br_smooth, 50.0f, 500.0f, "%.0f%%");
    Caption("panels & buttons only (icons unchanged). Location = which corner the rim hugs");
    Caption("(0\xC2\xB0 top 90\xC2\xB0 right 180\xC2\xB0 bottom 270\xC2\xB0 left); Reach = how far it extends; Smooth = fade");
    BitToggle(g.edge_tbl_remove, "Remove TR/BL Shadow");
    PanelSlider("TR/BL Fill Amount", &g.edge_tbl_fill, 0.0f, 2.0f, "%.2f");
    Caption("lifts the top-right & bottom-left corners so they don't read as dark");
    Glass::EndPanel(); }

    // ADAPTIVE OPACITY
    if (Section(app, "ADAPTIVE OPACITY", "Adaptive Opacity (auto) Strength Brightness Pivot Softness")) {
    BitToggle(g.edge_adapt_on, "Adaptive Opacity (auto)");
    PanelSlider("Strength", &g.edge_adapt_strength, 0.0f, 1.0f, "%.2f");
    PanelSlider("Brightness Pivot", &g.edge_adapt_pivot, 0.0f, 1.0f, "%.2f");
    PanelSlider("Softness", &g.edge_adapt_soft, 0.0f, 1.0f, "%.2f");
    Caption("brighter background -> more opaque glass, per-pixel. Pivot = brightness it kicks in");
    Glass::EndPanel(); }

    // CORNER SHAPE
    if (Section(app, "CORNER SHAPE", "Squircle Corners Squircle Power")) {
    BitToggle(g.edge_squircle_on, "Squircle Corners");
    PanelSlider("Squircle Power", &g.edge_squircle_power, 2.0f, 8.0f, "%.2f");
    Caption("2 = circular rounded-rect; higher = continuous-curvature squircle");
    Glass::EndPanel(); }

    // MAGNIFY LENS
    if (Section(app, "MAGNIFY LENS", "Lens Amount Lens Power Profile a Profile b Profile c Profile d")) {
    PanelSlider("Lens Amount", &g.edge_lens_amount, 0.0f, 1.0f, "%.2f");
    PanelSlider("Lens Power", &g.edge_lens_power, -8.0f, 8.0f, "%.2f");
    PanelSlider("Profile a", &g.edge_lens_a, 0.0f, 5.0f, "%.2f");
    PanelSlider("Profile b", &g.edge_lens_b, 0.0f, 5.0f, "%.2f");
    PanelSlider("Profile c", &g.edge_lens_c, 0.0f, 5.0f, "%.2f");
    PanelSlider("Profile d", &g.edge_lens_d, 0.0f, 5.0f, "%.2f");
    Caption("whole-surface bulge: content magnifies through the glass. Power < 0 = concave/inverted");
    Glass::EndPanel(); }

    // ANGULAR GLOW
    if (Section(app, "ANGULAR GLOW", "Glow Weight Glow Angle Band Start Band End Glow Bias Sweep Speed")) {
    PanelSlider("Glow Weight", &g.edge_glow_weight, -1.0f, 1.0f, "%.2f");
    PanelSlider("Glow Angle", &g.edge_glow_phase, -6.28f, 6.28f, "%.2f");
    PanelSlider("Band Start", &g.edge_glow_edge0, -1.0f, 1.0f, "%.2f");
    PanelSlider("Band End", &g.edge_glow_edge1, -1.0f, 1.0f, "%.2f");
    PanelSlider("Glow Bias", &g.edge_glow_bias, -1.0f, 1.0f, "%.2f");
    PanelSlider("Sweep Speed", &g.edge_glow_anim, 0.0f, 4.0f, "%.2f");
    Caption("directional rim sheen; Sweep Speed > 0 makes the glint rotate around the panel");
    Glass::EndPanel(); }

    // RIM LIGHT (TWO LIGHTS)
    if (Section(app, "RIM LIGHT (TWO LIGHTS)", "Light 1 Angle Light 1 Strength Light 2 Angle Light 2 Strength")) {
    PanelSlider("Light 1 Angle", &g.light_angle, 0.0f, 360.0f, "%.0f\xC2\xB0");
    PanelSlider("Light 1 Strength", &g.light_intensity, 0.0f, 3.0f, "%.2f");
    PanelSlider("Light 2 Angle", &g.light_angle2, 0.0f, 360.0f, "%.0f\xC2\xB0");
    PanelSlider("Light 2 Strength", &g.light_intensity2, 0.0f, 3.0f, "%.2f");
    Caption("0\xC2\xB0 top 90\xC2\xB0 right 180\xC2\xB0 bottom 270\xC2\xB0 left  -  raise Light 2 Strength to enable it");
    Glass::EndPanel(); }

    // MORE GLASS
    if (Section(app, "MORE GLASS", "Bevel Curvature Light Height Edge Shadow Cursor Glow Size Cursor Glow Sheen Grain Ambient Rim")) {
    PanelSlider("Bevel Curvature", &g.edge_bevel_tilt, 0.5f, 6.0f, "%.2f");
    PanelSlider("Light Height", &g.edge_light_height, 0.2f, 2.5f, "%.2f");
    PanelSlider("Edge Shadow", &g.edge_shadow, 0.0f, 2.0f, "%.2f");
    PanelSlider("Cursor Glow Size", &g.edge_cursor_size, 40.0f, 400.0f, "%.0f");
    PanelSlider("Cursor Glow", &g.edge_cursor_glow, 0.0f, 3.0f, "%.2f");
    PanelSlider("Sheen", &g.edge_sheen, 0.0f, 3.0f, "%.2f");
    PanelSlider("Grain", &g.edge_grain, 0.0f, 4.0f, "%.2f");
    PanelSlider("Ambient Rim", &g.edge_ambient_rim, 0.0f, 2.0f, "%.2f");
    Glass::EndPanel(); }

    // CONFIG FILE
    if (Section(app, "CONFIG FILE", "Save Current Look")) {
    if (Glass::Button("Save Current Look", true)) {
        app.glass_status = glass::SaveConfig(g) ? "Saved glass.cfg." : "Failed to write glass.cfg.";
    }
    Caption("Saves appearance, window size and position to glass.cfg.");
    Glass::EndPanel(); }

    // PRESETS
    if (Section(app, "PRESETS", "Save Load Slot")) {
    Caption("Save the current look into a slot, or load one back (window size/pos unaffected).");
    ImGui::Dummy(ImVec2(0, 2.0f * g_lay_dpi));
    for (int j = 1; j <= 6; ++j) {
        ImGui::PushID(j);
        char saveLabel[32], loadLabel[32];
        std::snprintf(saveLabel, sizeof(saveLabel), "Save %d", j);
        std::snprintf(loadLabel, sizeof(loadLabel), "Load %d", j);
        bool exists = GetFileAttributesW(glass::PresetPath(j).c_str()) != INVALID_FILE_ATTRIBUTES;
        if (Glass::Button(saveLabel, true, ImVec2(96.0f * g_lay_dpi, 34.0f * g_lay_dpi))) {
            glass::SavePreset(j, g);
        }
        ImGui::SameLine(0.0f, 8.0f * g_lay_dpi);
        if (Glass::Button(loadLabel, false, ImVec2(96.0f * g_lay_dpi, 34.0f * g_lay_dpi))) {
            GlassConfig loaded;
            if (glass::LoadPreset(j, loaded)) {
                loaded.window_width = g.window_width;
                loaded.window_height = g.window_height;
                loaded.window_x = g.window_x;
                loaded.window_y = g.window_y;
                loaded.gui_mode = g.gui_mode;
                g = loaded;
            }
        }
        ImGui::SameLine(0.0f, 10.0f * g_lay_dpi);
        const char* state = exists ? "saved" : "empty";
        const ImVec2 at = ImGui::GetCursorScreenPos(), size = ImGui::CalcTextSize(state);
        const float rowH = 34.0f * g_lay_dpi;
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x, at.y + (rowH - size.y) * 0.5f), Glass::InkSoftColor(), state);
        ImGui::Dummy(ImVec2(size.x, rowH));
        ImGui::PopID();
    }
    Glass::EndPanel(); }
}

void RenderCustomize(AppState& app) {
    GlassConfig& g = app.glass;
    app.shown_sections = 0;

    if (Section(app, "GUI MODE", "Simple Overly Complicated")) {
        const char* opts[2] = { "Simple", "Overly Complicated" };
        g.gui_mode = Glass::SegmentedControl("guimode", opts, 2, g.gui_mode);
        Glass::EndPanel();
    }
    const bool simple = g.gui_mode == 0;

    // APPEARANCE
    if (Section(app, "APPEARANCE", "Dark Light")) {
    {
        const char* opts[2] = { "Dark", "Light" };
        g.appearance = Glass::SegmentedControl("appr", opts, 2, g.appearance);
    }
    Glass::EndPanel(); }

    // ACCENT COLOR
    if (Section(app, "ACCENT COLOR", "Custom Colour")) {
    {
        ImVec2 base = ImGui::GetCursorScreenPos();
        int selected = -1;
        for (int i = 0; i < 16; ++i) {
            if (std::fabs(g.accent_r - kAccent16[i][0]) < 0.02f &&
                std::fabs(g.accent_g - kAccent16[i][1]) < 0.02f &&
                std::fabs(g.accent_b - kAccent16[i][2]) < 0.02f) { selected = i; break; }
        }
        for (int i = 0; i < 16; ++i) {
            int col = i & 7, row = i >> 3;
            ImVec2 cur(base.x + col * Lay(40.0f), base.y + row * Lay(40.0f));
            ImGui::PushID(i);
            ImGui::SetCursorScreenPos(cur);
            const float sz = Lay(30.0f);
            ImGui::InvisibleButton("##swatch", ImVec2(sz, sz));
            bool hov = ImGui::IsItemHovered();
            bool act = ImGui::IsItemActive();
            bool clicked = ImGui::IsItemDeactivated() && hov;
            ImGuiID id = ImGui::GetID("##swatch");
            Glass::Spring& sc = Glass::g->springs().Get((uint32_t)id, 1, Glass::SpringStyle::Bouncy, 1.0f);
            sc.target = act ? 0.8f : (hov ? 1.25f : 1.0f);
            sc.Tick(Glass::AnimDt());
            float s = std::max(0.8f, std::min(1.25f, sc.x));
            ImVec2 c(cur.x + sz * 0.5f, cur.y + sz * 0.5f);
            Glass::Primitive p;
            p.cx = c.x; p.cy = c.y; p.hw = sz * 0.5f * s; p.hh = sz * 0.5f * s;
            p.corner_radius = sz * 0.5f * s; p.fade = 1.0f; p.material = Glass::Material::Thin;
            Glass::g->Submit(p);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImU32 col32 = IM_COL32((int)(kAccent16[i][0] * 255.0f),
                                   (int)(kAccent16[i][1] * 255.0f),
                                   (int)(kAccent16[i][2] * 255.0f), 255);
            dl->AddCircleFilled(c, sz * 0.46f * s, col32, 32);
            if (i == selected) {
                dl->AddCircle(c, sz * 0.5f * s, IM_COL32(255, 255, 255, 235), 32, 2.0f * g_lay_dpi);
                Glass::DrawIcon(dl, Glass::Icon::Check, c, sz * 0.55f * s, IM_COL32(255, 255, 255, 255), 2.4f);
            }
            if (clicked) {
                g.accent_r = kAccent16[i][0];
                g.accent_g = kAccent16[i][1];
                g.accent_b = kAccent16[i][2];
            }
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(base.x, base.y + Lay(40.0f) * 2.0f + Lay(4.0f)));
        g_custom_rgb[0] = g.accent_r; g_custom_rgb[1] = g.accent_g; g_custom_rgb[2] = g.accent_b;
        Glass::ColorButton("Custom\xE2\x80\xA6", g_custom_rgb);
    }
    Glass::EndPanel(); }

    // BACKGROUND (simple look only)
    if (simple && Section(app, "BACKGROUND", "Color Shading Drift Speed Follow Mouse")) {
        g.simple_color = BackgroundSwatches(g.simple_color, g.appearance == 1);
        PanelSlider("Shading", &g.simple_shading, 0.0f, 1.0f, "%.2f");
        PanelSlider("Drift Speed", &g.simple_speed, 0.0f, 3.0f, "%.2f");
        BitToggle(g.simple_follow_mouse, "Light Follows Mouse");
        Glass::EndPanel();
    }

    // ACCESSIBILITY
    if (!simple && Section(app, "ACCESSIBILITY", "Reduce Transparency Increase Contrast Vibrant Colors")) {
    BitRowToggle(g.ui_reduce_transparency, Glass::Icon::EyeSlash, 0, "Reduce Transparency");
    BitRowToggle(g.ui_increase_contrast, Glass::Icon::Display, 0, "Increase Contrast");
    BitRowToggle(g.ui_vibrant_colors, Glass::Icon::Palette, 0, "Vibrant Colors");
    Glass::EndPanel(); }

    // SOUND
    if (Section(app, "SOUND", "Sound Effects")) {
    if (BitRowToggle(g.fx_sound, Glass::Icon::Speaker, 0, "Sound Effects")) {
        Glass::SetSfxEnabled(g.fx_sound != 0);
    }
    Glass::EndPanel(); }

    // WINDOW
    if (Section(app, "WINDOW", "Always on Top")) {
    BitRowToggle(g.always_on_top, Glass::Icon::ArrowUp, 0, "Always on Top");
    Glass::EndPanel(); }

    if (!simple) RenderGlassSettings(app);

    // RESET
    if (Section(app, "RESET", "Reset All Settings")) {
    if (Glass::Button("Reset All Settings", false)) {
        GlassConfig fresh;
        fresh.window_width = g.window_width; fresh.window_height = g.window_height;
        fresh.window_x = g.window_x; fresh.window_y = g.window_y;
        fresh.gui_mode = g.gui_mode;
        app.glass = fresh;
    }
    Glass::EndPanel(); }

    if (app.shown_sections == 0) Caption("No settings match your search.");
}

void DrawTopPill(ImDrawList* dl, float x, float y, const char* text, ImU32 dotCol) {
    const float h = 26.0f * g_lay_dpi;
    ImVec2 ts = ImGui::CalcTextSize(text);
    float w = ts.x + 36.0f * g_lay_dpi;
    Glass::Primitive p;
    p.cx = x + w * 0.5f; p.cy = y + h * 0.5f; p.hw = w * 0.5f; p.hh = h * 0.5f;
    p.corner_radius = h * 0.5f; p.fade = 1.0f; p.material = Glass::Material::Thin;
    Glass::g->Submit(p);
    dl->AddCircleFilled(ImVec2(x + 14.0f * g_lay_dpi, y + h * 0.5f), 3.6f * g_lay_dpi, dotCol, 16);
    dl->AddText(ImVec2(x + 24.0f * g_lay_dpi, y + (h - ts.y) * 0.5f), Glass::InkColor(), text);
}

// The camera picture is 1280 x 960.
constexpr float kSensorAspect = 1280.0f / 960.0f;

// A name tag for each thing tracking recognises, with a line to it, kept inside the picture.
void DrawFound(ImDrawList* dl, const std::vector<StcFound>& found, ImVec2 mn, ImVec2 mx) {
    static const char* const kNames[STC_KINDS] = { "CV1 headset", "Touch L", "Touch R" };
    const float sx = (mx.x - mn.x) / SensorCam::kWidth, sy = (mx.y - mn.y) / SensorCam::kHeight;
    const ImU32 line = IM_COL32(255, 255, 255, 215);
    std::vector<ImVec4> used;
    dl->PushClipRect(mn, mx, true);
    for (const StcFound& f : found) {
        const float pad = Lay(9.0f);
        const ImVec2 a(mn.x + f.left * sx - pad, mn.y + f.top * sy - pad), b(mn.x + f.right * sx + pad, mn.y + f.bottom * sy + pad);
        dl->AddRect(a, b, line, Lay(8.0f), 0, 1.5f);

        char sure[16];
        snprintf(sure, sizeof(sure), "%d%%", (int)std::lround(f.sure * 100.0f));
        const char* name = kNames[f.kind];
        const ImVec2 ns = ImGui::CalcTextSize(name), ps = ImGui::CalcTextSize(sure);
        const ImVec2 size(ns.x + ps.x + Lay(28.0f), ns.y + Lay(12.0f));
        const float reach = Lay(26.0f), edge = Lay(8.0f);
        // Tags fan out: up and away from the other things, so the lines do not cross. If there is no room, the
        // other corners; never over another tag.
        float others = 0.0f;
        for (const StcFound& o : found) others += (o.left + o.right) - (f.left + f.right);
        const bool leftFirst = others > 0.0f;
        ImVec2 at, from;
        for (int i = 0; i < 4; ++i) {
            const bool left = ((i & 1) != 0) != leftFirst, down = (i & 2) != 0;
            from = ImVec2(left ? a.x + Lay(8.0f) : b.x - Lay(8.0f), down ? b.y : a.y);
            at = ImVec2(left ? from.x - reach - size.x : from.x + reach, down ? from.y + reach : from.y - reach - size.y);
            bool ok = at.x >= mn.x + edge && at.y >= mn.y + edge && at.x + size.x <= mx.x - edge && at.y + size.y <= mx.y - edge;
            for (const ImVec4& u : used) ok = ok && (at.x > u.z || at.x + size.x < u.x || at.y > u.w || at.y + size.y < u.y);
            if (ok) break;
        }
        at.x = std::floor(std::clamp(at.x, mn.x + edge, std::max(mn.x + edge, mx.x - edge - size.x)));
        at.y = std::floor(std::clamp(at.y, mn.y + edge, std::max(mn.y + edge, mx.y - edge - size.y)));
        const ImVec2 to(at.x + size.x, at.y + size.y);
        used.push_back(ImVec4(at.x, at.y, to.x, to.y));
        dl->AddLine(from, ImVec2(std::clamp(from.x, at.x + Lay(8.0f), to.x - Lay(8.0f)), from.y < at.y ? at.y : to.y), line, 1.5f);
        dl->AddRectFilled(at, to, IM_COL32(20, 20, 24, 225), Lay(9.0f));
        dl->AddRect(at, to, IM_COL32(255, 255, 255, 60), Lay(9.0f));
        dl->AddText(ImVec2(at.x + Lay(10.0f), at.y + Lay(6.0f)), IM_COL32(255, 255, 255, 255), name);
        dl->AddText(ImVec2(to.x - Lay(10.0f) - ps.x, at.y + Lay(6.0f)), IM_COL32(190, 190, 198, 255), sure);
    }
    dl->PopClipRect();
}

bool ActionPanel(const char* title, Glass::Icon icon, const char* name, const char* note, const char* button, bool primary, bool usable);

// How recalibrating goes, a line each.
std::string RoomText(const AppState& app) {
    const RoomState& r = app.room;
    char line[96];
    std::string text;
    if (r.state == ROOM_ENDING) return "Stopping...";
    if (r.state == ROOM_FAILED) return std::string("The sensors were not recalibrated\n") + r.note;
    if (r.state == ROOM_SAVED) {
        text = r.older ? "Sensors unchanged. Kept the previous calibration." : "Sensor positions saved";
        if (!r.older && r.apart > 0) { snprintf(line, sizeof(line), r.sensors > 2 ? "\nThe farthest two are %.2f m apart" : "\nThey are %.2f m apart", r.apart); text += line; }
        if (!r.older && r.exact && r.within > 0) { snprintf(line, sizeof(line), "\nMeasured twice, the same to within %.0f mm", std::max(1.0f, r.within * 1000)); text += line; }
        if (!r.older && !r.exact && r.sensors > 1) text += "\nStopped early: they get more exact if you finish";
        return text;
    }
    // Stays up the whole time. Until the sensors have started, their number is that of the ones plugged in.
    const size_t sensors = r.sensors > 0 ? (size_t)r.sensors : app.sensors.size();
    const std::string hold = std::string("Hold the headset where ") + (sensors > 2 ? "all the sensors" : sensors == 2 ? "both sensors" : "the sensor") +
                             " can see it for the duration of the test";
    if (r.state == ROOM_STARTING) return hold + "\n" + (*r.note ? r.note : "Starting...");
    text = r.solved ? "Keep the headset visible and sweep slowly across the room" : hold;
    for (int i = 0; i < r.sensors; ++i) {
        std::string name = r.sensor[i].serial;
        for (const SensorInfo& s : app.sensors) if (s.serial == r.sensor[i].serial) name = s.name.substr(0, s.name.find("  ("));
        text += "\n" + name + (r.sensor[i].sees ? ": sees the headset" : r.sensor[i].on ? ": cannot see the headset" : ": starting");
    }
    if (!r.solved) {
        snprintf(line, sizeof(line), r.sensors > 1 ? "\n%d / %d shared flashes" : "\n%d / %d flashes", r.have, r.need);
        text += line;
        if (r.need && r.have >= r.need) text += "\nHold steady briefly, then tilt the headset a little";
    } else {
        snprintf(line, sizeof(line), "\n%d / %d positions sampled", r.places, r.places_need);
        text += line;
        text += r.places < r.places_need ? "\nMove about 15 cm or tilt about 20 degrees for a new position" :
            "\nChecking agreement. Try a different height or angle.";
    }
    if (*r.note) text += std::string("\n") + r.note;
    return text;
}

// A separate preference: never open the preview or touch sensor settings here.
void RoomViewSelector(const AppState& app) {
    static const auto path = Cv1Paths::RedoneData(std::filesystem::path(util::ExeDir()) / L"driver" / L"redone") + L"\\steamvr\\room-view.txt";
    static std::string serial = [] {
        std::ifstream in(path);
        std::string s;
        std::getline(in, s);
        return s;
    }();
    static bool failed = false;
    std::vector<const char*> labels{ "Disabled" };
    std::vector<std::string> ids{ "" };
    int choice = 0;
    for (const auto& sensor : app.sensors) {
        if (sensor.serial.empty()) continue;
        if (sensor.serial == serial) choice = (int)ids.size();
        labels.push_back(sensor.name.c_str());
        ids.push_back(sensor.serial);
    }
    const std::string missing = "Offline  (" + serial + ")";
    if (!serial.empty() && !choice) {
        choice = (int)ids.size();
        labels.push_back(missing.c_str());
        ids.push_back(serial);
    }
    Glass::SectionHeader("STEAMVR ROOM VIEW");
    if (Glass::Dropdown("room-view", labels.data(), (int)labels.size(), &choice, ImGui::GetContentRegionAvail().x, "Disabled")) {
        const auto tmp = path + L".new";
        std::ofstream out(tmp, std::ios::trunc);
        out << ids[choice] << '\n';
        out.close();
        failed = !out || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!failed) serial = ids[choice];
    }
    ImGui::PushStyleColor(ImGuiCol_Text, Glass::InkSoftColor());
    ImGui::TextWrapped("%s", failed ? "Could not save the Room View camera."
        : "Shares a fixed sensor view with SteamVR camera apps. Restart SteamVR after changes.");
    ImGui::PopStyleColor();
}

void RenderSensors(AppState& app) {
    // A box for the camera picture: as large as fits without changing shape, with the controls in one row below it.
    // The panel under that is reached by scrolling: the picture does not get smaller for it.
    const float gap = Lay(14.0f), fieldH = 42.0f, checkH = Lay(24.0f);
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const float w = std::floor(std::min(room.x, (room.y - gap - fieldH - Lay(6.0f)) * kSensorAspect));
    const float h = std::floor(w / kSensorAspect);
    if (w < 1.0f || h < 1.0f) return;
    Glass::Primitive box;
    box.cx = at.x + room.x * 0.5f; box.cy = at.y + h * 0.5f;
    box.hw = w * 0.5f; box.hh = h * 0.5f;
    box.corner_radius = Lay(15.0f);   // same as the panels
    box.fade = 1.0f; box.material = Glass::Material::Thin;
    Glass::g->Submit(box);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (app.camera_picture) {
        // Slightly inside the box, so the box's edge stays visible around it.
        const ImVec2 in(2.0f, 1.5f);
        dl->AddImageRounded((ImTextureID)(intptr_t)app.camera_picture,
                            ImVec2(box.cx - box.hw + in.x, box.cy - box.hh + in.y),
                            ImVec2(box.cx + box.hw - in.x, box.cy + box.hh - in.y),
                            ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, box.corner_radius - in.x);
        DrawFound(dl, app.found, ImVec2(box.cx - box.hw + in.x, box.cy - box.hh + in.y),
                  ImVec2(box.cx + box.hw - in.x, box.cy + box.hh - in.y));
    } else {
        // Each line centred by itself.
        const std::string note = app.show_room ? RoomText(app) : app.camera_note;
        const float lineH = ImGui::GetTextLineHeight() + Lay(4.0f);
        const float lines = 1.0f + (float)std::count(note.begin(), note.end(), '\n');
        float y = std::floor(box.cy - (lines * lineH - Lay(4.0f)) * 0.5f);
        for (size_t from = 0; from <= note.size(); y += lineH) {
            const size_t to = std::min(note.find('\n', from), note.size());
            const std::string line = note.substr(from, to - from);
            dl->AddText(ImVec2(std::floor(box.cx - ImGui::CalcTextSize(line.c_str()).x * 0.5f), y),
                        Glass::InkSoftColor(), line.c_str());
            from = to + 1;
        }
    }

    std::vector<const char*> names;
    int picked = -1;
    for (const SensorInfo& s : app.sensors) {
        if (s.path == app.sensor) picked = (int)names.size();
        names.push_back(s.name.c_str());
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + gap));
    const bool measuring = app.room.state == ROOM_STARTING || app.room.state == ROOM_LOOKING || app.room.state == ROOM_ENDING;
    const float listW = std::floor(room.x * 0.5f);
    ImGui::BeginDisabled(names.empty() || measuring);
    if (Glass::Dropdown("sensor", names.data(), (int)names.size(), &picked, listW,
                        names.empty() ? "No sensor plugged in" : "Choose a sensor"))
        app.sensor = app.sensors[picked].path;
    ImGui::EndDisabled();

    // Lets go of the sensor so its camera switches off.
    const bool canUnload = !app.sensor.empty() && !measuring;
    const float unloadW = Lay(110.0f);
    ImGui::SetCursorScreenPos(ImVec2(at.x + room.x - unloadW, at.y + h + gap));
    ImGui::BeginDisabled(!canUnload);
    Glass::g->SetSubmitFade(canUnload ? 1.0f : 0.5f);
    if (Glass::Button("Unload", false, ImVec2(unloadW, fieldH))) app.sensor.clear();
    Glass::g->SetSubmitFade(1.0f);
    ImGui::EndDisabled();

    // In the middle of the space between the list and the button.
    const float listEnd = at.x + listW, unloadStart = at.x + room.x - unloadW;
    const float checkW = checkH + 10.0f + ImGui::CalcTextSize("Show tracking").x;
    ImGui::SetCursorScreenPos(ImVec2(std::floor((listEnd + unloadStart - checkW) * 0.5f),
                                     std::floor(at.y + h + gap + (fieldH - checkH) * 0.5f)));
    Glass::Checkbox("Show tracking", &app.show_tracking);

    // Why nothing can be recognised, at the bottom of the picture.
    if (app.show_tracking && app.camera_picture && !app.track_note.empty()) {
        const ImVec2 size = ImGui::CalcTextSize(app.track_note.c_str());
        const ImVec2 to(std::floor(box.cx + size.x * 0.5f + Lay(10.0f)), std::floor(box.cy + box.hh - Lay(12.0f)));
        const ImVec2 from(to.x - size.x - Lay(20.0f), to.y - size.y - Lay(12.0f));
        dl->AddRectFilled(from, to, IM_COL32(20, 20, 24, 225), Lay(9.0f));
        dl->AddText(ImVec2(from.x + Lay(10.0f), from.y + Lay(6.0f)), IM_COL32(255, 255, 255, 255), app.track_note.c_str());
    }

    // Works out anew where every sensor is. Pressed again while it does that, it stops, and the old positions stay.
    const bool headset = std::any_of(app.driver.device, app.driver.device + app.driver.devices, [](const Cv1Device& d) { return d.kind == CV1_HEADSET; });
    const char* note = measuring ? "Hold the headset where the sensors can see it"
        : names.empty() ? "Plug in a sensor first"
        : app.driver_loaded && !headset ? "Plug in the headset first"
        : app.steamvr_connected ? "Close SteamVR first" : "For a sensor that is new or was moved";
    const bool usable = measuring ? app.room.state != ROOM_ENDING : !names.empty() && (headset || !app.driver_loaded) && !app.steamvr_connected;
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + gap + fieldH + gap));
    if (ActionPanel("CALIBRATION", Glass::Icon::Crosshairs, "Recalibrate sensors", note, measuring ? (app.room.solved ? "Done" : "Stop") : "Calibrate", !measuring, usable)) app.recalibrate = true;
    RoomViewSelector(app);
}

const ImU32 kGood = IM_COL32(52, 199, 89, 255), kWarn = IM_COL32(255, 214, 10, 255), kBad = IM_COL32(255, 69, 58, 255),
            kIdle = IM_COL32(150, 157, 172, 255);

// What a row is about: its icon and name.
struct Part { Glass::Icon icon; const DeviceIcon* picture; std::string name; };

Part Describe(const AppState& app, const Cv1Device& d) {
    if (d.kind == CV1_FREETOUCH) return { Glass::Icon::Link, nullptr, "FreeTouch receiver  (" + std::string(d.serial) + ")" };
    if (d.kind == CV1_HEADSET) return { Glass::Icon::Headset, nullptr, "CV1 headset" };
    if (d.kind == CV1_TOUCH_LEFT) return { Glass::Icon::None, &app.icons[ICON_TOUCH_LEFT], "Touch L" };
    if (d.kind == CV1_TOUCH_RIGHT) return { Glass::Icon::None, &app.icons[ICON_TOUCH_RIGHT], "Touch R" };
    for (const SensorInfo& s : app.sensors) if (s.serial == d.serial) return { Glass::Icon::Sensor, nullptr, s.name };
    return { Glass::Icon::Sensor, nullptr, *d.serial ? "Sensor  (" + std::string(d.serial) + ")" : "Sensor" };
}

struct Charge { std::string text; int level = -1; bool low = false; };   // the battery of a controller

Charge ChargeReading(const AppState& app, int mv, int level, bool low) {
    if (!mv) return {};
    char text[16];
    if (app.headset_settings.battery_percent) std::snprintf(text, sizeof(text), "%d%%", level);
    else std::snprintf(text, sizeof(text), "%.2f V", mv / 1000.0);
    return { text, level, low };
}

Charge ChargeOf(const AppState& app, int side) {
    const Cv1Status& now = app.driver;
    return ChargeReading(app, now.battery[side], now.battery_level[side], now.battery_low[side]);
}

// One row: what it is about on the left, how it is on the right. In a list it lights up under the mouse. True if clicked.
bool StatusRow(const Part& part, const char* state, ImU32 dot, const char* note = nullptr, bool opens = false, const char* action = nullptr, const Charge& charge = {}) {
    Glass::ListRow r;
    r.action = action;
    r.battery = charge.level; r.battery_text = charge.text.c_str(); r.battery_color = charge.low ? kWarn : 0;
    r.title = part.name.c_str(); r.note = note;
    r.state = state; r.dot = dot;
    r.icon = part.icon;
    if (part.picture && part.picture->view) {
        r.picture = (ImTextureID)(intptr_t)part.picture->view;
        r.picture_size = ImVec2((float)part.picture->w, (float)part.picture->h);
    }
    r.clickable = opens;
    r.hover = dot != 0;   // not for "Nothing connected" and the like
    return Glass::ListItem("row", r);
}

int PageOf(const Cv1Device& d) { return d.kind == CV1_HEADSET ? kHeadsetTab : d.kind == CV1_SENSOR ? kSensorsTab : kControllersTab; }

const char* TouchState(int state) {
    return state == CV1_TOUCH_AWAKE ? "Connected" : state == CV1_TOUCH_ASLEEP ? "Asleep" : state == CV1_TOUCH_ENDING ? "Turning off..." : "Not connected";
}

// A device and the worst that is wrong with it.
bool DeviceRow(const AppState& app, const Cv1Device& d, bool opens = false) {
    const Cv1Status& now = app.driver;
    const Cv1Problem* worst = nullptr;
    for (int k = 0; k < now.problems; ++k) {
        const Cv1Problem& p = now.problem[k];
        if (p.device.kind == d.kind && !std::strcmp(p.device.serial, d.serial) && (!worst || (p.serious && !worst->serious))) worst = &p;
    }
    const int touch = d.kind == CV1_TOUCH_LEFT ? now.touch_state[0] : d.kind == CV1_TOUCH_RIGHT ? now.touch_state[1] : CV1_TOUCH_AWAKE;
    const Charge charge = d.kind == CV1_TOUCH_LEFT || d.kind == CV1_TOUCH_RIGHT ? ChargeOf(app, d.kind == CV1_TOUCH_RIGHT) : Charge{};
    if (!worst) return StatusRow(Describe(app, d), TouchState(touch), touch == CV1_TOUCH_AWAKE ? kGood : kIdle, nullptr, opens, nullptr, charge);
    return StatusRow(Describe(app, d), *worst->brief ? worst->brief : worst->serious ? "Error" : "Warning", worst->serious ? kBad : kWarn, nullptr, opens, nullptr, charge);
}

void RenderStatus(AppState& app) {
    Cv1Status& now = app.driver;
    std::stable_sort(now.device, now.device + now.devices, [&](const Cv1Device& a, const Cv1Device& b) {   // sensors by number
        return a.kind != b.kind ? a.kind < b.kind : a.kind == CV1_SENSOR && Describe(app, a).name < Describe(app, b).name; });
    Glass::BeginList("CONNECTED");
    int open = -1;
    auto row = [&](const Cv1Device& d, int n, auto draw) {
        ImGui::PushID(n);
        if (draw()) open = PageOf(d);
        ImGui::PopID();
    };
    for (int i = 0; i < now.devices; ++i) row(now.device[i], i, [&] { return DeviceRow(app, now.device[i], true); });
    if (!now.devices) StatusRow({ Glass::Icon::Headset, nullptr, "Nothing connected" }, "", 0);
    Glass::EndList();

    Glass::BeginList("ERRORS");
    if (!app.driver_loaded) StatusRow({ Glass::Icon::XCircle, nullptr, "cv1.dll is missing" }, "Error", kBad);
    else if (!now.problems) StatusRow({ Glass::Icon::CheckCircle, nullptr, "No errors" }, "", 0);
    for (const bool serious : { true, false }) for (int k = 0; k < now.problems; ++k) {   // errors first
        const Cv1Problem& p = now.problem[k];
        if (p.serious != serious) continue;
        Part part = Describe(app, p.device);
        std::string note = part.name.substr(0, part.name.find("  ("));
        if (*p.detail) note += std::string(", ") + p.detail;
        if (p.error.code) note += std::string("  -  ") + p.error.name + " (" + std::to_string(p.error.code) + ")";
        part.name = p.error.text;
        row(p.device, 100 + k, [&] { return StatusRow(part, serious ? "Error" : "Warning", serious ? kBad : kWarn, note.c_str(), true); });
    }
    Glass::EndList();
    if (open >= 0) app.tab = open;
}

// A panel with one thing to do: what it is and when to do it on the left, the button on the right. True if pressed.
bool ActionPanel(const char* title, Glass::Icon icon, const char* name, const char* note, const char* button, bool primary, bool usable) {
    Glass::BeginPanel(title);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float right = at.x + ImGui::GetContentRegionAvail().x;
    StatusRow({ icon, nullptr, name }, "", 0, note);
    const ImVec2 after = ImGui::GetCursorScreenPos(), size(Lay(110.0f), Lay(36.0f));
    ImGui::SetCursorScreenPos(ImVec2(right - size.x - Lay(6.0f), at.y + Lay(29.0f) - size.y * 0.5f));
    ImGui::BeginDisabled(!usable);
    Glass::g->SetSubmitFade(usable ? 1.0f : 0.5f);
    const bool pressed = Glass::Button(button, primary, size);
    Glass::g->SetSubmitFade(1.0f);
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(after.x, after.y - ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    Glass::EndPanel();
    return pressed;
}

static bool showUpdate = false;

void RenderDriver(AppState& app) {
    if (Updates::available.load() && ActionPanel("APP UPDATE", Glass::Icon::Microchip,
            "CV1 Redone", "A newer build is available.", "View update", true, true))
        showUpdate = true;
    const Cv1Headset& h = app.headset;
    Glass::BeginPanel("STEAMVR DRIVER");
    if (!app.driver_loaded || !h.steamvr)
        StatusRow({ Glass::Icon::Microchip, nullptr, "CV1 driver" }, app.driver_loaded ? "SteamVR is not installed" : "cv1.dll is missing", kBad);
    else {
        // SteamVR reads its list of drivers when it starts, so a change while it runs counts from the next start.
        const char* state = !app.install_note.empty() ? app.install_note.c_str()
            : app.install_waits ? (h.installed ? "Registered. Restart SteamVR to use it." : "Unregistered. Restart SteamVR to finish.")
            : h.installed ? "Registered" : "Unregistered";
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float right = at.x + ImGui::GetContentRegionAvail().x;
        StatusRow({ Glass::Icon::Microchip, nullptr, "CV1 driver" }, "", kIdle, state);
        const ImVec2 after = ImGui::GetCursorScreenPos(), size(Lay(110.0f), Lay(36.0f));
        ImGui::SetCursorScreenPos(ImVec2(right - size.x - Lay(6.0f), at.y + Lay(29.0f) - size.y * 0.5f));
        if (Glass::Button(h.installed ? "Unregister" : "Register", !h.installed, size)) {
            const char* why = Driver::Install(!h.installed);
            app.install_note = why ? why : "";
            if (!why) app.install_waits = app.steamvr_connected && !app.install_waits;   // changed back: as it was when SteamVR started
        }
        ImGui::SetCursorScreenPos(ImVec2(after.x, after.y - ImGui::GetStyle().ItemSpacing.y));
        ImGui::Dummy(ImVec2(0, 0));
    }
    Glass::EndPanel();

    if (!app.driver_loaded) return;
    const std::string failed = "Windows did not do it (error " + std::to_string(h.usb_error) + ")";
    const char* state = h.usb_busy ? "Windows is asking or working on it"
        : h.usb_missing ? "Its files are missing (driver\\meta\\sensor)"
        : h.usb_restart ? "Restart the PC to finish"
        : h.usb_error ? failed.c_str()
        : app.steamvr_connected ? (h.usb_driver ? "Installed. Close SteamVR to uninstall it." : "Close SteamVR to install it.")
        : h.usb_driver ? "Installed" : "Not installed. The sensors need it.";
    if (ActionPanel("USB DRIVER", Glass::Icon::Sensor, "Sensor driver", state, h.usb_driver ? "Uninstall" : "Install", !h.usb_driver, !h.usb_busy && !app.steamvr_connected))
        Driver::UsbDriver(!h.usb_driver);
}

void RenderHeadset(AppState& app) {
    const Cv1Headset& h = app.headset;
    Cv1Settings& s = app.headset_settings;

    Glass::BeginPanel("HEADSET");
    const Part headset{ Glass::Icon::Headset, nullptr, "CV1 headset" };
    if (h.running && h.connected) StatusRow(headset, h.worn ? (s.always_worn ? "Worn (override)" : "Worn") : "Not worn", h.worn ? kGood : kIdle);
    else {
        const Cv1Device* d = std::find_if(app.driver.device, app.driver.device + app.driver.devices, [](const Cv1Device& d) { return d.kind == CV1_HEADSET; });
        if (d == app.driver.device + app.driver.devices) StatusRow(headset, "Not connected", kIdle);
        else DeviceRow(app, *d);
    }
    Glass::EndPanel();

    Glass::BeginPanel("SETTINGS");
    Glass::RowToggle(Glass::Icon::None, 0, "3 DOF", &s.three_dof);   // without the sensors
    Glass::RowToggle(Glass::Icon::None, 0, "Disable Proximity Sensor", &s.always_worn);
    Glass::RowToggle(Glass::Icon::None, 0, "Auto Digital IPD", &s.auto_ipd);
    if (!s.auto_ipd) {
        PanelSlider("Digital IPD", &s.ipd, kIpdMin, kIpdMax, "%.1f mm");
        s.ipd = std::round(s.ipd * 10.0f) * 0.1f;
    }
    Glass::EndPanel();
}

// The driver reads this preference while running.
void ControllerTrackingSelector() {
    static const auto path = Cv1Paths::RedoneData(std::filesystem::path(util::ExeDir()) / L"driver" / L"redone") + L"\\steamvr\\controller-tracking.txt";
    static int preference = [] {
        std::ifstream in(path);
        std::string version;
        std::getline(in, version);
        return version == "Meta" ? 2 : version == "3.0" ? 1 : 0;
    }();
    const char* modes[] = { "Redone 2.0", "Redone 3.0 (experimental)", "Meta (experimental)" };
    int choice = preference;
    if (Glass::Dropdown("controller-tracking", modes, 3, &choice, ImGui::CalcItemWidth(), modes[0])) {
        const auto rift = std::filesystem::path(path).parent_path().parent_path() / L"meta-test" / L"Rift.dll";
        if (choice == 2 && !MetaFile::Get(rift.wstring(), (HWND)ImGui::GetMainViewport()->PlatformHandleRaw)) return;
        const auto tmp = path + L".new";
        std::ofstream out(tmp, std::ios::trunc);
        out << (choice == 2 ? "Meta\n" : choice == 1 ? "3.0\n" : "2.0\n");
        out.close();
        if (out && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            preference = choice;
        else
            MessageBoxW(nullptr, L"Could not save the controller tracking mode.", L"CV1 Redone", MB_OK | MB_ICONWARNING);
    }
}

void RenderControllers(AppState& app) {
    static int page = 0;
    const char* pages[] = { "Devices", "Settings" };
    // SegmentedControl uses 90% of the remaining width. Center it over the cards.
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x / 11.0f);
    page = Glass::SegmentedControl("controller-page", pages, 2, page);
    ImGui::Spacing();
    if (page == 1) {
        Glass::BeginPanel("TRACKING ALGORITHM");
        ControllerTrackingSelector();
        Glass::EndPanel();

        Glass::BeginPanel("VIBRATION");
        PanelSlider("Strength", &app.headset_settings.vibration, 0.0f, kMaxVibration, "%.0f%%");
        app.headset_settings.vibration = std::round(app.headset_settings.vibration);
        Glass::EndPanel();
        return;
    }

    const Cv1Status& now = app.driver;
    Cv1Receiver ft{};
    if (kFreeTouchEnabled) Driver::Receiver(ft);
    int receivers = 0;
    for (int i = 0; i < now.devices; ++i) if (kFreeTouchEnabled && now.device[i].kind == CV1_FREETOUCH) {
        if (!receivers++) Glass::BeginList("USB RECEIVERS");
        ImGui::PushID(now.device[i].serial);
        const bool active = !std::strcmp(ft.port, now.device[i].serial);
        const char* state = !active ? "Detected" : ft.pairing ? "Pairing" : ft.turningOff ? "Turning off..." : ft.ready ? "Ready" : "Checking";
        StatusRow(Describe(app, now.device[i]), state, active && ft.ready ? kGood : kIdle);
        ImGui::PopID();
    }
    if (receivers) Glass::EndList();
    Glass::BeginList("PAIRED CONTROLLERS");
    std::vector<Cv1Touch> all(now.touch, now.touch + now.touches);
    for (int side = 0; side < 2; ++side)   // connected, but not in the list: the headset has not said which one it is itself
        if (now.touch_state[side] != CV1_TOUCH_OFF && std::none_of(all.begin(), all.end(), [&](const Cv1Touch& t) { return t.side == side; })) all.push_back({ side, "?", true });
    for (size_t i = 0; i < all.size(); ++i) {
        const int side = all[i].side, state = all[i].current ? now.touch_state[side] : CV1_TOUCH_OFF;
        const std::string serial = all[i].serial;
        // A controller moved to the receiver may still be in the headset's history.
        if (serial.size() > 1 && state == CV1_TOUCH_OFF &&
            std::any_of(std::begin(ft.serial), std::end(ft.serial), [&](const auto& id) { return serial == id; })) continue;
        const Cv1Device d{ side ? CV1_TOUCH_RIGHT : CV1_TOUCH_LEFT, {} };
        Part part = Describe(app, d);
        const char* detail = serial.size() > 1 ? serial.c_str() : nullptr;
        ImGui::PushID((int)i);
        if (now.radio_off) StatusRow(part, "Headset radio is off", kBad, detail);
        else {
            // While SteamVR runs our driver passes it on. Another driver would not.
            const bool can = (state == CV1_TOUCH_AWAKE || state == CV1_TOUCH_ASLEEP) && (!app.steamvr_connected || app.headset.running);
            if (StatusRow(part, TouchState(state), state == CV1_TOUCH_AWAKE ? kGood : kIdle, detail, can, "Turn off", all[i].current ? ChargeOf(app, side) : Charge{})) Driver::TurnOff(side);
        }
        ImGui::PopID();
    }
    bool left = false, right = false;
    for (const Cv1Touch& touch : all) (touch.side ? right : left) = true;
    bool extra = false;
    for (int i = 0; i < kReceiverSlots; ++i) if (ft.side[i]) {
        extra = true;
        ImGui::PushID(100 + i);
        Part part{ Glass::Icon::Gamepad, nullptr, "Touch" };
        if (ft.side[i] > 1) part = Describe(app, Cv1Device{ ft.side[i] == 2 ? CV1_TOUCH_LEFT : CV1_TOUCH_RIGHT, {} });
        const char* detail = ft.serial[i][0] ? ft.serial[i] : nullptr;
        static bool low[kReceiverSlots]{};
        const int mv = ft.live[i] ? ft.mv[i] : 0;
        const int level = TouchBattery::Level(mv, app.headset_settings.battery_nimh);
        low[i] = mv && TouchBattery::Low(level, low[i]);
        if (StatusRow(part, ft.turningOff && ft.live[i] ? "Turning off..." : ft.live[i] ? "Connected (FreeTouch)" : "Not connected (FreeTouch)", ft.live[i] ? kGood : kIdle,
                      detail, ft.CanTurnOff(i), "Turn off", ChargeReading(app, mv, level, low[i])))
            Driver::ReceiverOff(ft.chip, 2 * i + ft.side[i]);
        ImGui::PopID();
    }
    if (all.empty() && !extra) StatusRow({ Glass::Icon::Gamepad, nullptr, "No controllers yet" }, "", 0, "Press a button on one to find it, or pair it below");
    Glass::EndList();

    // Only headset pairing restarts the HMD. Never silently fall back from a receiver request.
    const Cv1Pairing& p = app.pairing;
    const bool on = p.state != CV1_PAIR_OFF && p.state != CV1_PAIR_FAILED, headset = std::any_of(now.device, now.device + now.devices,
        [](const Cv1Device& d) { return d.kind == CV1_HEADSET; });
    const bool ready = app.driver_loaded && headset && !app.steamvr_connected;
    const char* paired = p.left ? "Touch L is paired" : p.right ? "Touch R is paired" : nullptr;
    const char* note = p.state == CV1_PAIR_STARTING ? "Restarting the headset in pairing mode..."
        : p.state == CV1_PAIR_SAVING ? "Pairing..."
        : p.state == CV1_PAIR_ENDING ? (paired ? paired : "Finishing...")
        : p.state == CV1_PAIR_WAITING ? "Hold Menu + Y (left) or Oculus + B (right) until it blinks"
        : !headset ? "Plug in the headset first"
        : app.steamvr_connected ? "Close SteamVR first"
        : p.state == CV1_PAIR_FAILED ? p.note
        : paired ? paired : "For a controller that does not connect";
    const bool useReceiver = kFreeTouchEnabled && (ft.pairing || (!on && left && right));
    if (useReceiver) {
        const bool available = std::find(std::begin(ft.side), std::end(ft.side), 0) != std::end(ft.side);
        const char* target = ft.pairing ? "FreeTouch: hold Menu + Y (left) or Oculus + B (right)"
            : !receivers ? "Plug in a FreeTouch receiver for another controller"
            : receivers > 1 ? "Connect just one FreeTouch receiver to pair"
            : !ft.port[0] ? "Waiting for FreeTouch. Close other apps using the receiver"
            : !ft.ready ? (*ft.note ? ft.note : "Checking FreeTouch...")
            : !available ? "All four FreeTouch slots are occupied"
            : *ft.note ? ft.note : "FreeTouch will pair the next controller";
        const bool canPair = receivers == 1 && ft.ready && !ft.pairing && available;
        if (ActionPanel("PAIRING", Glass::Icon::Link, "Pair controller", target, ft.pairing ? "Pairing..." : "Pair", true, canPair))
            Driver::Receiver(ft, true);
    } else {
        const bool usable = on ? p.state == CV1_PAIR_WAITING : ready;
        if (ActionPanel("PAIRING", Glass::Icon::Link, "Pair controller", ready && !on && p.state != CV1_PAIR_FAILED && !paired ?
            "Pair with the CV1 headset" : note, on ? "Stop" : "Pair", !on, usable)) {
            Driver::Pair(!on);
        }
    }

    Glass::BeginPanel("BATTERY");
    Glass::RowToggle(Glass::Icon::None, 0, "Show battery percentage", &app.headset_settings.battery_percent);
    Glass::RowToggle(Glass::Icon::None, 0, "Rechargeable batteries (NiMH, 1.2 V)", &app.headset_settings.battery_nimh);
    Glass::EndPanel();
}

// ---------------------------------------------------------------------------
// Tabs: add a row here to add a tab.
// ---------------------------------------------------------------------------

struct Tab { const char* label; Glass::Icon icon; void (*render)(AppState&); };
const Tab kTabs[] = {
    { "Status",    Glass::Icon::HeartPulse,  RenderStatus },
    { "Headset",   Glass::Icon::Headset, RenderHeadset },
    { "Controllers", Glass::Icon::Gamepad, RenderControllers },
    { "Sensors",   Glass::Icon::Sensor, RenderSensors },
    { "Driver",    Glass::Icon::Microchip, RenderDriver },
    { "Customize", Glass::Icon::Gear,   RenderCustomize },
};
constexpr int kTabCount = (int)(sizeof(kTabs) / sizeof(kTabs[0]));

// Said once each time the app is started: Meta's app is in the way, or the sensors have no driver, as after uninstalling it.
void StartPopups(AppState& app) {
    enum Asked { kNothing, kMeta, kDriver, kUpdate, kNotice };
    static bool announced = false, web = false;
    static Asked asking = kNothing;
    static bool said_meta = false, said_driver = false;
    static double missing = -1;
    const Cv1Headset& h = app.headset;
    const double now = ImGui::GetTime();
    const int update = Updates::available.load();
    // Meta's uninstaller takes a while; until it is done the driver could go again.
    if (h.meta_app || h.usb_driver || h.usb_busy || h.usb_restart) missing = -1;
    else if (missing < 0) missing = now;
    if (asking == kNothing && app.driver_loaded && h.meta_app && !said_meta) {
        said_meta = true;
        asking = kMeta;
        Glass::AlertOpen("Meta's app is installed", "This works better without it: both want the headset. Only games from Meta's own store need it.", "Uninstall", "Not now");
    } else if (asking == kNothing && app.driver_loaded && !said_driver && !app.steamvr_connected && missing >= 0 && now - missing > (said_meta ? 10 : 0)) {
        said_driver = true;
        asking = kDriver;
        Glass::AlertOpen("The sensors have no driver", "Uninstalling Meta's app removes it too. Put it back? Windows asks first.", "Install", "Not now");
    }
    if (asking == kNothing && update && (!announced || showUpdate) && !Glass::AlertShown() && !app.show_room) {
        announced = true;
        showUpdate = false;
        asking = kUpdate;
        web = Updates::WebInstall();
        char message[192];
        std::snprintf(message, sizeof(message), "Build %d is available. You have %d.\n%s\nEsc to dismiss.", update, CV1_BUILD,
            web ? "Installing closes CV1 Redone. Exit SteamVR first." : "Use the web installer to enable in-app updates.");
        Glass::AlertOpen("Out of date", message, web ? "Install update" : "GitHub", web ? "GitHub" : "Later");
    }
    const int answer = Glass::DrawAlert();
    if (asking == kUpdate && answer >= 0) {
        asking = kNothing;
        const char* error = nullptr;
        if (answer == (web ? 1 : 0)) {
            if ((INT_PTR)ShellExecuteW(nullptr, L"open", L"https://github.com/Substitutee/CV1Redone",
                                      nullptr, nullptr, SW_SHOWNORMAL) <= 32)
                error = "Could not open GitHub. Try again from the Driver tab.";
        } else if (web) {
            if (app.steamvr_connected) error = "Exit SteamVR, then choose View update in the Driver tab.";
            else if (app.headset.usb_busy || app.show_room) error = "Wait for setup to finish, then retry from the Driver tab.";
            else if (Updates::Install()) PostQuitMessage(0);
            else error = "Update cancelled or unavailable. Retry from the Driver tab or run Repair in the web installer.";
        }
        if (error) {
            Glass::AlertOpen("Update pending", error, "OK", nullptr);
            asking = kNotice;
        }
        return;
    }
    if (answer == 0 && asking == kMeta) Driver::UninstallMeta();
    if (answer == 0 && asking == kDriver) Driver::UsbDriver(true);
    if (answer >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) asking = kNothing;
}

} // namespace

void SimpleBackground(int choice, bool light, float rgb[3]) {
    const Shade& s = kBackgrounds[choice & 7];
    for (int i = 0; i < 3; ++i) rgb[i] = light ? s.light[i] : s.dark[i];
}

void RenderApp(AppState& app) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    g_lay_dpi = 1.0f;

    // Card sits inside the window with room around it for its shadow.
    const float cardX = vp->Pos.x + Lay(kCardInset);
    const float cardY = vp->Pos.y + Lay(kCardInset);
    const float cardW = vp->Size.x - Lay(kCardInset * 2.0f);
    const float cardH = vp->Size.y - Lay(kCardInset * 2.0f);
    const float cardBottom = cardY + cardH;
    const float originX = cardX + Lay(22.0f);
    const float originY = cardY + Lay(22.0f);
    const float sidebarW = Lay(231.0f);
    const float contentX = originX + sidebarW + Lay(30.0f);
    const float contentW = cardX + cardW - Lay(22.0f) - contentX;
    const float contentTop = originY + Lay(50.0f);

    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f * g_lay_dpi, 8.0f * g_lay_dpi));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                 ImGuiWindowFlags_NoBackground);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    Glass::g->ClearClipRect();
    Glass::Primitive shell;
    shell.cx = cardX + cardW * 0.5f; shell.cy = cardY + cardH * 0.5f;
    shell.hw = cardW * 0.5f;         shell.hh = cardH * 0.5f;
    shell.corner_radius = Lay(30.0f);
    shell.fade = 1.0f; shell.elevate = 1.25f; shell.material = Glass::Material::Regular;
    Glass::g->Submit(shell);

    // ---- Sidebar -----------------------------------------------------------
    {
        const float size = 20.0f * g_lay_dpi;
        dl->AddText(g_font_semibold, size, ImVec2(originX + Lay(10.0f), originY + Lay(20.0f) - size * 0.5f),
                    Glass::InkColor(), "Cv1Redone");
    }

    static Glass::Icon icons[kTabCount];
    static const char* labels[kTabCount];
    for (int i = 0; i < kTabCount; ++i) { icons[i] = kTabs[i].icon; labels[i] = kTabs[i].label; }
    ImGui::SetCursorScreenPos(ImVec2(originX, originY + Lay(64.0f)));
    app.tab = Glass::SidebarNav("nav", icons, labels, nullptr, kTabCount, app.tab,
                                sidebarW - Lay(8.0f), Lay(50.0f));

    const float dx = originX + sidebarW + Lay(10.0f);
    dl->AddLine(ImVec2(dx, cardY + Lay(4.0f)), ImVec2(dx, cardBottom - Lay(4.0f)), IM_COL32(0, 0, 0, 28), 1.0f);
    dl->AddLine(ImVec2(dx + 1.0f, cardY + Lay(4.0f)), ImVec2(dx + 1.0f, cardBottom - Lay(4.0f)),
                IM_COL32(255, 255, 255, 40), 1.0f);

    // ---- Search ------------------------------------------------------------
    ImGui::SetCursorScreenPos(ImVec2(contentX, originY));
    if (Glass::SearchField(app.search, (int)sizeof(app.search), "Search", 240.0f * g_lay_dpi) && app.search[0])
        app.tab = kCustomizeTab;   // the settings are what gets searched

    // ---- SteamVR status, far right -----------------------------------------
    {
        const char* text = app.headset.in_steamvr ? "SteamVR Connected" : app.steamvr_connected ? "SteamVR Not Connected" : "SteamVR Offline";
        const float w = ImGui::CalcTextSize(text).x + Lay(36.0f);
        DrawTopPill(dl, contentX + contentW - w, originY + Lay(7.0f), text,
                    app.headset.in_steamvr ? IM_COL32(52, 199, 89, 255) : IM_COL32(150, 157, 172, 255));
    }

    // ---- Content: runs to the bottom edge of the card -----------------------
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, Lay(16.0f)));
    ImGui::SetCursorScreenPos(ImVec2(contentX, contentTop));
    ImGui::PushID(app.tab);
    ImGui::BeginChild("content", ImVec2(contentW, cardBottom - contentTop),
                      ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    Glass::g->SetClipRect(contentX, contentTop, contentX + contentW, cardBottom);
    kTabs[app.tab].render(app);
    Glass::g->ClearClipRect();
    ImGui::EndChild();
    ImGui::PopID();

    // Color picker modal (root-level overlay)
    Glass::g->BeginOverlay();
    Glass::DrawColorPickerModal();
    StartPopups(app);
    // Persist any custom-picked accent back into the config.
    if (std::fabs(app.glass.accent_r - g_custom_rgb[0]) > 1e-5f ||
        std::fabs(app.glass.accent_g - g_custom_rgb[1]) > 1e-5f ||
        std::fabs(app.glass.accent_b - g_custom_rgb[2]) > 1e-5f) {
        bool matches = false;
        for (int i = 0; i < 16; ++i) {
            if (std::fabs(g_custom_rgb[0] - kAccent16[i][0]) < 0.01f &&
                std::fabs(g_custom_rgb[1] - kAccent16[i][1]) < 0.01f &&
                std::fabs(g_custom_rgb[2] - kAccent16[i][2]) < 0.01f) matches = true;
        }
        if (!matches) {
            app.glass.accent_r = g_custom_rgb[0];
            app.glass.accent_g = g_custom_rgb[1];
            app.glass.accent_b = g_custom_rgb[2];
        }
    }

    // Drag the window by any empty part of the sidebar or top bar; by everything around a pop-up while there is one.
    const ImVec2 m = ImGui::GetIO().MousePos;
    const bool onCard = m.x >= cardX && m.x < cardX + cardW && m.y >= cardY && m.y < cardBottom;
    const bool onContent = m.x >= contentX && m.y >= contentTop;
    app.drag_started = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && onCard &&
                       (Glass::AlertShown() ? !Glass::AlertContains(m) : !onContent && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive());

    ImGui::End();
    ImGui::PopStyleVar(2);
}
