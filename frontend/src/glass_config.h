// glass_config.h - every look setting, and glass.cfg load/save.
#pragma once

#include <string>

struct GlassConfig {
    // Window
    int    window_width        = 1000;
    int    window_height       = 760;
    int    window_x            = -1;
    int    window_y            = -1;
    int    always_on_top       = 0;

    // Appearance
    int    appearance          = 0;     // 0 dark, 1 light
    float  accent_r            = 0.02f;
    float  accent_g            = 0.48f;
    float  accent_b            = 1.0f;
    float  font_scale          = 1.0f;
    float  ui_scale            = 1.0f;

    // Light (two independent rim lights)
    float  light_angle         = 308.6f;
    float  light_intensity     = 0.474f;
    float  light_angle2        = 130.4f;
    float  light_intensity2    = 0.490f;

    // Material (frosted glass body)
    float  material_blur       = 1.0f;
    float  material_opacity    = 0.306f;
    float  material_saturation = 1.35f;
    float  material_refraction = 24.49f;
    float  material_chroma     = 30.0f;
    float  material_edge       = 0.485f;
    float  material_shadow     = 0.046f;
    float  material_flow       = 16.0f;

    // Glass edge (rim light)
    float  edge_fresnel_exp    = 2.551f;
    float  edge_bevel_scale    = 1.0f;
    float  edge_lip            = 0.6f;
    float  edge_specular_exp   = 62.42f;
    float  edge_specular_amt   = 1.071f;
    float  edge_front_amt      = 1.332f;
    float  edge_back_amt       = 2.281f;
    float  edge_sat_pop        = 1.439f;
    float  edge_bevel_tilt     = 0.5f;
    float  edge_light_height   = 0.2f;
    float  edge_shadow         = 2.0f;
    float  edge_cursor_size    = 40.0f;
    float  edge_cursor_glow    = 0.0f;
    float  edge_sheen          = 1.056f;
    float  edge_grain          = 4.0f;
    float  edge_ambient_rim    = 2.0f;
    float  edge_front_spread   = 430.5f;
    float  edge_back_spread    = 341.7f;
    float  edge_panel_br_spread = 437.7f;
    float  edge_panel_br_smooth = 400.0f;
    float  edge_panel_rim_angle = 330.6f;
    int    edge_tbl_remove     = 1;
    float  edge_tbl_fill       = 2.0f;
    int    edge_adapt_on       = 0;
    float  edge_adapt_strength = 0.35f;
    float  edge_adapt_pivot    = 0.60f;
    float  edge_adapt_soft     = 0.30f;
    int    edge_smooth_refraction = 0;
    int    edge_squircle_on    = 0;
    float  edge_squircle_power = 5.0f;
    float  edge_lens_amount    = 1.0f;
    float  edge_lens_power     = 4.0f;
    float  edge_lens_a         = 1.505f;
    float  edge_lens_b         = 2.020f;
    float  edge_lens_c         = 2.143f;
    float  edge_lens_d         = 3.214f;
    float  edge_glow_weight    = 0.388f;
    float  edge_glow_phase     = 1.089f;
    float  edge_glow_edge0     = 0.102f;
    float  edge_glow_edge1     = -0.571f;
    float  edge_glow_bias      = 0.0f;
    float  edge_glow_anim      = 0.857f;

    // Effects
    int    fx_sound            = 1;
    int    fx_cursor           = 1;
    int    fx_auto_hide        = 0;
    int    fx_show_fps         = 0;

    // Which look is on, and the settings of the simple one
    int    gui_mode            = 1;     // 0 simple, 1 overly complicated
    int    simple_color        = 0;
    float  simple_shading      = 0.6f;
    float  simple_speed        = 1.0f;
    int    simple_follow_mouse = 1;

    // Accessibility
    float  popup_blur          = 0.0f;
    int    ui_reduce_transparency = 0;
    int    ui_increase_contrast = 0;
    int    ui_vibrant_colors   = 0;
};

namespace glass {

// GLASS_CONFIG env var overrides the path, otherwise glass.cfg next to the exe
// (or in a parent folder). A missing file is created from the default template.
std::wstring ConfigPath();
std::wstring PresetPath(int index);   // "\glass_preset_%d.cfg" next to the exe

// Parse "key = value  # comment" lines; unknown/invalid values keep defaults.
void ParseText(const std::string& text, GlassConfig& cfg);

std::string Serialize(const GlassConfig& cfg);

// LoadConfig: resolve path, create default template if missing, parse.
// SaveConfig: write the Serialize() form to ConfigPath().
bool LoadConfig(GlassConfig& cfg);
bool SaveConfig(const GlassConfig& cfg);
bool LoadPreset(int index, GlassConfig& cfg);
bool SavePreset(int index, const GlassConfig& cfg);

} // namespace glass
