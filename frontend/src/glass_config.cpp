// glass_config.cpp - glass.cfg load/save.
#include "glass_config.h"
#include "common.h"
#include "../../driver/redone/src/data_path.h"
#include "glass_template.inc"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace {

std::string ToLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

std::string StripComment(const std::string& s) {
    size_t p = s.find('#');
    return (p == std::string::npos) ? s : s.substr(0, p);
}

bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring ParentDir(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    std::wstring parent = path.substr(0, slash);
    // Stop at drive roots such as "C:".
    if (parent.size() == 2 && parent[1] == L':') return std::wstring();
    return parent;
}

bool ReadFileBytes(const std::wstring& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool WriteFileBytes(const std::wstring& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(bytes.data(), (std::streamsize)bytes.size());
    return out.good();
}

// GLASS_CONFIG override, otherwise walk up from the exe dir
// looking for an existing glass.cfg (up to 6 parent hops).
std::wstring FindExistingConfig() {
    if (Cv1Paths::DataRoot(util::ExeDir()) != util::ExeDir()) return {};
    std::string env = util::WideToUtf8(util::GetEnvW(L"GLASS_CONFIG"));
    if (!env.empty() && env.size() <= 0x102) {
        std::wstring probe = util::Utf8ToWide(env);
        if (FileExists(probe)) return probe;
    }
    std::wstring dir = util::ExeDir();
    for (int i = 0; i <= 6 && !dir.empty(); ++i) {
        std::wstring probe = dir + L"\\glass.cfg";
        if (FileExists(probe)) return probe;
        dir = ParentDir(dir);
    }
    return std::wstring();
}

void ClampF(float& v, float lo, float hi) {
    if (!(v >= lo)) v = lo;      // also catches NaN
    if (v > hi) v = hi;
}
void ClampI(int& v, int lo, int hi) {
    if (v < lo) v = lo;
    if (v > hi) v = hi;
}

template <typename T>
void Append(std::string& out, const char* fmt, T value) {
    char buf[256];
    int n = std::snprintf(buf, sizeof(buf), fmt, value);
    if (n > 0) out.append(buf, (size_t)n);
}

} // namespace

namespace glass {

std::wstring ConfigPath() {
    std::wstring found = FindExistingConfig();
    if (!found.empty()) return found;
    return Cv1Paths::DataRoot(util::ExeDir()) + L"\\glass.cfg";
}

std::wstring PresetPath(int index) {
    wchar_t name[64]{};
    std::swprintf(name, 64, L"\\glass_preset_%d.cfg", index);
    return Cv1Paths::DataRoot(util::ExeDir()) + name;
}

void ParseText(const std::string& text, GlassConfig& cfg) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = ToLower(Trim(t.substr(0, eq)));
        std::string val = Trim(StripComment(t.substr(eq + 1)));
        if (val.empty()) continue;

        char* end = nullptr;
        double num = std::strtod(val.c_str(), &end);
        if (end == val.c_str()) continue;   // invalid -> keep default
        auto asF = [&]() { return (float)num; };
        auto asI = [&]() { return (int)std::lround(num); };

        // Window
        if (key == "window.width")        { int v = asI(); if (v > 0) { ClampI(v, 320, 7680); cfg.window_width = v; } }
        else if (key == "window.height")  { int v = asI(); if (v > 0) { ClampI(v, 240, 4320); cfg.window_height = v; } }
        else if (key == "window.x")       cfg.window_x = asI();
        else if (key == "window.y")       cfg.window_y = asI();
        else if (key == "window.always_on_top") cfg.always_on_top = asI() ? 1 : 0;
        // Appearance
        else if (key == "appearance")     cfg.appearance = asI() ? 1 : 0;
        else if (key == "accent_r")       { float v = asF(); ClampF(v, 0.f, 1.f); cfg.accent_r = v; }
        else if (key == "accent_g")       { float v = asF(); ClampF(v, 0.f, 1.f); cfg.accent_g = v; }
        else if (key == "accent_b")       { float v = asF(); ClampF(v, 0.f, 1.f); cfg.accent_b = v; }
        else if (key == "font_scale")     { float v = asF(); ClampF(v, 0.6f, 2.0f); cfg.font_scale = v; }
        else if (key == "ui_scale")       { float v = asF(); ClampF(v, 0.5f, 3.0f); cfg.ui_scale = v; }
        // Mode
        else if (key == "gui.mode")       cfg.gui_mode = asI() ? 1 : 0;
        else if (key == "simple.color")   { int v = asI(); ClampI(v, 0, 7); cfg.simple_color = v; }
        else if (key == "simple.shading") { float v = asF(); ClampF(v, 0.f, 1.f); cfg.simple_shading = v; }
        else if (key == "simple.speed")   { float v = asF(); ClampF(v, 0.f, 3.f); cfg.simple_speed = v; }
        else if (key == "simple.follow_mouse") cfg.simple_follow_mouse = asI() ? 1 : 0;
        // Accessibility
        else if (key == "ui.popup_blur")  { float v = asF(); ClampF(v, 0.f, 1.f); cfg.popup_blur = v; }
        else if (key == "ui.reduce_transparency") cfg.ui_reduce_transparency = asI() ? 1 : 0;
        else if (key == "ui.increase_contrast") cfg.ui_increase_contrast = asI() ? 1 : 0;
        else if (key == "ui.vibrant_colors") cfg.ui_vibrant_colors = asI() ? 1 : 0;
        // Light
        else if (key == "light.angle")    cfg.light_angle = asF();
        else if (key == "light.intensity") { float v = asF(); ClampF(v, 0.f, 3.f); cfg.light_intensity = v; }
        else if (key == "light.angle2")   cfg.light_angle2 = asF();
        else if (key == "light.intensity2") { float v = asF(); ClampF(v, 0.f, 3.f); cfg.light_intensity2 = v; }
        // Material
        else if (key == "material.blur")       { float v = asF(); ClampF(v, 0.f, 1.f); cfg.material_blur = v; }
        else if (key == "material.opacity")    { float v = asF(); ClampF(v, 0.f, 1.f); cfg.material_opacity = v; }
        else if (key == "material.saturation") { float v = asF(); ClampF(v, 0.f, 4.f); cfg.material_saturation = v; }
        else if (key == "material.refraction") { float v = asF(); ClampF(v, 0.f, 120.f); cfg.material_refraction = v; }
        else if (key == "material.chroma")     { float v = asF(); ClampF(v, 0.f, 30.f); cfg.material_chroma = v; }
        else if (key == "material.edge")       { float v = asF(); ClampF(v, 0.f, 3.f); cfg.material_edge = v; }
        else if (key == "material.shadow")     { float v = asF(); ClampF(v, 0.f, 1.f); cfg.material_shadow = v; }
        else if (key == "material.flow")       { float v = asF(); ClampF(v, 0.f, 24.f); cfg.material_flow = v; }
        // Edge
        else if (key == "edge.fresnel_exp")    { float v = asF(); ClampF(v, 0.5f, 8.f); cfg.edge_fresnel_exp = v; }
        else if (key == "edge.bevel_scale")    { float v = asF(); ClampF(v, 0.1f, 1.f); cfg.edge_bevel_scale = v; }
        else if (key == "edge.lip")            { float v = asF(); ClampF(v, 0.f, 1.f); cfg.edge_lip = v; }
        else if (key == "edge.specular_exp")   { float v = asF(); ClampF(v, 4.f, 200.f); cfg.edge_specular_exp = v; }
        else if (key == "edge.specular_amt")   { float v = asF(); ClampF(v, 0.f, 4.f); cfg.edge_specular_amt = v; }
        else if (key == "edge.front_amt")      { float v = asF(); ClampF(v, 0.f, 4.f); cfg.edge_front_amt = v; }
        else if (key == "edge.back_amt")       { float v = asF(); ClampF(v, 0.f, 4.f); cfg.edge_back_amt = v; }
        else if (key == "edge.sat_pop")        { float v = asF(); ClampF(v, 0.f, 4.f); cfg.edge_sat_pop = v; }
        else if (key == "edge.bevel_tilt")     { float v = asF(); ClampF(v, 0.5f, 6.f); cfg.edge_bevel_tilt = v; }
        else if (key == "edge.light_height")   { float v = asF(); ClampF(v, 0.2f, 2.5f); cfg.edge_light_height = v; }
        else if (key == "edge.shadow")         { float v = asF(); ClampF(v, 0.f, 2.f); cfg.edge_shadow = v; }
        else if (key == "edge.cursor_size")    { float v = asF(); ClampF(v, 40.f, 400.f); cfg.edge_cursor_size = v; }
        else if (key == "edge.cursor_glow")    { float v = asF(); ClampF(v, 0.f, 3.f); cfg.edge_cursor_glow = v; }
        else if (key == "edge.sheen")          { float v = asF(); ClampF(v, 0.f, 3.f); cfg.edge_sheen = v; }
        else if (key == "edge.grain")          { float v = asF(); ClampF(v, 0.f, 4.f); cfg.edge_grain = v; }
        else if (key == "edge.ambient_rim")    { float v = asF(); ClampF(v, 0.f, 2.f); cfg.edge_ambient_rim = v; }
        else if (key == "edge.front_spread")   cfg.edge_front_spread = asF();
        else if (key == "edge.back_spread")    cfg.edge_back_spread = asF();
        else if (key == "edge.panel_br_spread") cfg.edge_panel_br_spread = asF();
        else if (key == "edge.panel_br_smooth") cfg.edge_panel_br_smooth = asF();
        else if (key == "edge.panel_rim_angle") cfg.edge_panel_rim_angle = asF();
        else if (key == "edge.tbl_remove")     cfg.edge_tbl_remove = asI() ? 1 : 0;
        else if (key == "edge.tbl_fill")       cfg.edge_tbl_fill = asF();
        else if (key == "edge.adapt_on")       cfg.edge_adapt_on = asI() ? 1 : 0;
        else if (key == "edge.adapt_strength") cfg.edge_adapt_strength = asF();
        else if (key == "edge.adapt_pivot")    cfg.edge_adapt_pivot = asF();
        else if (key == "edge.adapt_soft")     cfg.edge_adapt_soft = asF();
        else if (key == "edge.smooth_refraction") cfg.edge_smooth_refraction = asI() ? 1 : 0;
        else if (key == "edge.squircle_on")    cfg.edge_squircle_on = asI() ? 1 : 0;
        else if (key == "edge.squircle_power") cfg.edge_squircle_power = asF();
        else if (key == "edge.lens_amount")    cfg.edge_lens_amount = asF();
        else if (key == "edge.lens_power")     cfg.edge_lens_power = asF();
        else if (key == "edge.lens_a")         cfg.edge_lens_a = asF();
        else if (key == "edge.lens_b")         cfg.edge_lens_b = asF();
        else if (key == "edge.lens_c")         cfg.edge_lens_c = asF();
        else if (key == "edge.lens_d")         cfg.edge_lens_d = asF();
        else if (key == "edge.glow_weight")    cfg.edge_glow_weight = asF();
        else if (key == "edge.glow_phase")     cfg.edge_glow_phase = asF();
        else if (key == "edge.glow_edge0")     cfg.edge_glow_edge0 = asF();
        else if (key == "edge.glow_edge1")     cfg.edge_glow_edge1 = asF();
        else if (key == "edge.glow_bias")      cfg.edge_glow_bias = asF();
        else if (key == "edge.glow_anim")      cfg.edge_glow_anim = asF();
        // Effects
        else if (key == "fx.sound")       cfg.fx_sound = asI() ? 1 : 0;
        else if (key == "fx.cursor")      cfg.fx_cursor = asI() ? 1 : 0;
        else if (key == "fx.auto_hide")   cfg.fx_auto_hide = asI() ? 1 : 0;
        else if (key == "fx.show_fps")    cfg.fx_show_fps = asI() ? 1 : 0;
    }
}

std::string Serialize(const GlassConfig& c) {
    std::string o;
    o.reserve(4096);
    o += "# Glass Overlay configuration (saved from the Customize page).\n";
    o += "# Edit and relaunch; missing/invalid values fall back to defaults and are clamped.\n";
    o += "\n# ---- Window ----\n";
    Append(o, "window.width        = %d\n", c.window_width);
    Append(o, "window.height       = %d\n", c.window_height);
    Append(o, "window.x            = %d\n", c.window_x);
    Append(o, "window.y            = %d\n", c.window_y);
    Append(o, "window.always_on_top = %d\n", c.always_on_top);
    o += "\n# ---- Appearance ----\n";
    Append(o, "appearance          = %d\n", c.appearance);
    Append(o, "accent_r            = %.3f\n", c.accent_r);
    Append(o, "accent_g            = %.3f\n", c.accent_g);
    Append(o, "accent_b            = %.3f\n", c.accent_b);
    Append(o, "font_scale          = %.3f\n", c.font_scale);
    Append(o, "ui_scale            = %.3f\n", c.ui_scale);
    o += "\n# ---- Light (rim outline location) ----\n";
    Append(o, "light.angle         = %.1f\n", c.light_angle);
    Append(o, "light.intensity     = %.3f\n", c.light_intensity);
    Append(o, "light.angle2        = %.1f\n", c.light_angle2);
    Append(o, "light.intensity2    = %.3f\n", c.light_intensity2);
    o += "\n# ---- Material ----\n";
    Append(o, "material.blur       = %.3f\n", c.material_blur);
    Append(o, "material.opacity    = %.3f\n", c.material_opacity);
    Append(o, "material.saturation = %.3f\n", c.material_saturation);
    Append(o, "material.refraction = %.2f\n", c.material_refraction);
    Append(o, "material.chroma     = %.2f\n", c.material_chroma);
    Append(o, "material.edge       = %.3f\n", c.material_edge);
    Append(o, "material.shadow     = %.3f\n", c.material_shadow);
    Append(o, "material.flow       = %.2f\n", c.material_flow);
    o += "\n# ---- Glass edge ----\n";
    Append(o, "edge.fresnel_exp    = %.3f\n", c.edge_fresnel_exp);
    Append(o, "edge.bevel_scale    = %.3f\n", c.edge_bevel_scale);
    Append(o, "edge.lip            = %.3f\n", c.edge_lip);
    Append(o, "edge.specular_exp   = %.2f\n", c.edge_specular_exp);
    Append(o, "edge.specular_amt   = %.3f\n", c.edge_specular_amt);
    Append(o, "edge.front_amt      = %.3f\n", c.edge_front_amt);
    Append(o, "edge.back_amt       = %.3f\n", c.edge_back_amt);
    Append(o, "edge.sat_pop        = %.3f\n", c.edge_sat_pop);
    Append(o, "edge.bevel_tilt     = %.3f\n", c.edge_bevel_tilt);
    Append(o, "edge.light_height   = %.3f\n", c.edge_light_height);
    Append(o, "edge.shadow         = %.3f\n", c.edge_shadow);
    Append(o, "edge.cursor_size    = %.1f\n", c.edge_cursor_size);
    Append(o, "edge.cursor_glow    = %.3f\n", c.edge_cursor_glow);
    Append(o, "edge.sheen          = %.3f\n", c.edge_sheen);
    Append(o, "edge.grain          = %.3f\n", c.edge_grain);
    Append(o, "edge.ambient_rim    = %.3f\n", c.edge_ambient_rim);
    Append(o, "edge.front_spread   = %.1f\n", c.edge_front_spread);
    Append(o, "edge.back_spread    = %.1f\n", c.edge_back_spread);
    Append(o, "edge.panel_br_spread = %.1f\n", c.edge_panel_br_spread);
    Append(o, "edge.panel_br_smooth = %.1f\n", c.edge_panel_br_smooth);
    Append(o, "edge.panel_rim_angle = %.1f\n", c.edge_panel_rim_angle);
    Append(o, "edge.tbl_remove      = %d\n", c.edge_tbl_remove);
    Append(o, "edge.tbl_fill        = %.3f\n", c.edge_tbl_fill);
    Append(o, "edge.adapt_on        = %d\n", c.edge_adapt_on);
    Append(o, "edge.adapt_strength  = %.3f\n", c.edge_adapt_strength);
    Append(o, "edge.adapt_pivot     = %.3f\n", c.edge_adapt_pivot);
    Append(o, "edge.adapt_soft      = %.3f\n", c.edge_adapt_soft);
    Append(o, "edge.smooth_refraction = %d\n", c.edge_smooth_refraction);
    Append(o, "edge.squircle_on     = %d\n", c.edge_squircle_on);
    Append(o, "edge.squircle_power  = %.3f\n", c.edge_squircle_power);
    Append(o, "edge.lens_amount     = %.3f\n", c.edge_lens_amount);
    Append(o, "edge.lens_power      = %.3f\n", c.edge_lens_power);
    Append(o, "edge.lens_a          = %.3f\n", c.edge_lens_a);
    Append(o, "edge.lens_b          = %.3f\n", c.edge_lens_b);
    Append(o, "edge.lens_c          = %.3f\n", c.edge_lens_c);
    Append(o, "edge.lens_d          = %.3f\n", c.edge_lens_d);
    Append(o, "edge.glow_weight     = %.3f\n", c.edge_glow_weight);
    Append(o, "edge.glow_phase      = %.3f\n", c.edge_glow_phase);
    Append(o, "edge.glow_edge0      = %.3f\n", c.edge_glow_edge0);
    Append(o, "edge.glow_edge1      = %.3f\n", c.edge_glow_edge1);
    Append(o, "edge.glow_bias       = %.3f\n", c.edge_glow_bias);
    Append(o, "edge.glow_anim       = %.3f\n", c.edge_glow_anim);
    o += "\n# ---- Effects ----\n";
    Append(o, "fx.sound            = %d\n", c.fx_sound);
    Append(o, "fx.cursor           = %d\n", c.fx_cursor);
    Append(o, "fx.auto_hide        = %d\n", c.fx_auto_hide);
    Append(o, "fx.show_fps         = %d\n", c.fx_show_fps);
    o += "\n# ---- GUI mode ----\n";
    Append(o, "gui.mode            = %d\n", c.gui_mode);
    Append(o, "simple.color        = %d\n", c.simple_color);
    Append(o, "simple.shading      = %.3f\n", c.simple_shading);
    Append(o, "simple.speed        = %.3f\n", c.simple_speed);
    Append(o, "simple.follow_mouse = %d\n", c.simple_follow_mouse);
    o += "\n# ---- Accessibility ----\n";
    Append(o, "ui.popup_blur       = %.3f\n", c.popup_blur);
    Append(o, "ui.reduce_transparency = %d\n", c.ui_reduce_transparency);
    Append(o, "ui.increase_contrast = %d\n", c.ui_increase_contrast);
    Append(o, "ui.vibrant_colors = %d\n", c.ui_vibrant_colors);
    return o;
}

bool LoadConfig(GlassConfig& cfg) {
    std::wstring path = ConfigPath();
    if (FileExists(path)) {
        std::string text;
        if (!ReadFileBytes(path, text)) return false;
        GlassConfig fresh;              // missing/invalid keys keep defaults
        ParseText(text, fresh);
        cfg = fresh;
        return true;
    }
    // Not found anywhere: the original writes the default template next to the exe.
    std::wstring target = Cv1Paths::DataRoot(util::ExeDir()) + L"\\glass.cfg";
    WriteFileBytes(target, std::string(kGlassTemplate));
    GlassConfig fresh;
    ParseText(std::string(kGlassTemplate), fresh);
    cfg = fresh;
    return true;
}

bool SaveConfig(const GlassConfig& cfg) {
    return WriteFileBytes(ConfigPath(), Serialize(cfg));
}

bool LoadPreset(int index, GlassConfig& cfg) {
    std::string text;
    if (!ReadFileBytes(PresetPath(index), text)) return false;
    GlassConfig fresh;
    ParseText(text, fresh);
    cfg = fresh;
    return true;
}

bool SavePreset(int index, const GlassConfig& cfg) {
    return WriteFileBytes(PresetPath(index), Serialize(cfg));
}

} // namespace glass
