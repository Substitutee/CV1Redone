#pragma once
static const char kGlassTemplate[] = R"GLASS(# ============================================================================
#  Glass Overlay configuration.  Edit and relaunch.  Lines starting with # are
#  comments.  Any missing or invalid value falls back to the default shown.
#  Values are clamped to safe ranges, so the app can never be broken from here.
# ============================================================================

# ---- Window --------------------------------------------------------------
window.width        = 1000      # logical px (before DPI scaling)
window.height       = 760
window.x            = -1        # -1 = center horizontally on the primary screen
window.y            = -1        # -1 = center vertically
window.always_on_top = 0        # 0 / 1

# ---- Appearance ----------------------------------------------------------
appearance          = 0         # 0 dark, 1 light
accent_r            = 0.02      # accent colour (0..1)
accent_g            = 0.48
accent_b            = 1.0
font_scale          = 1.0       # text-only scale, 0.6 .. 2.0
ui_scale            = 1.0       # whole-GUI scale (text + layout), 0.5 .. 3.0

# ---- Light (where the bright rim outlines sit) — TWO independent lights --
light.angle         = 308.6     # light 1 angle: 0=top 90=right 180=bottom 270=left (clockwise)
light.intensity     = 0.474     # light 1 strength (0..3)
light.angle2        = 130.4     # light 2 angle
light.intensity2    = 0.490     # light 2 strength (0 = off; raise to enable the 2nd outline)

# ---- Material (frosted glass body) --------------------------------------
material.blur       = 1.0       # 0 crisp .. 1 heavy frost
material.opacity    = 0.306     # tint opacity 0..1
material.saturation = 1.35      # vibrancy of the backdrop 0..4
material.refraction = 24.49     # edge lensing strength (px) 0..120
material.chroma     = 30.0      # chromatic dispersion at the rim (px) 0..30
material.edge       = 0.485     # edge-highlight intensity 0..3
material.shadow     = 0.046     # drop-shadow strength 0..1
material.flow       = 16.0      # animated liquid warp (px) 0..24 (0 = static)

# ---- Glass edge (the rim light) -----------------------------------------
edge.fresnel_exp    = 2.551     # rim falloff: LOWER = wider/softer lip (0.5..8)
edge.bevel_scale    = 1.0       # bevel width as fraction of half-size (0.1..1)
edge.lip            = 0.6       # brightness of the continuous all-around lip (0..1)
edge.specular_exp   = 62.42     # specular tightness: HIGHER = sharper glint (4..200)
edge.specular_amt   = 1.071     # specular hotspot intensity (0..4)
edge.front_amt      = 1.332     # top-left reflection rim brightness (0..4)
edge.back_amt       = 2.281     # bottom-right refraction-exit rim brightness (0..4)
edge.sat_pop        = 1.439     # extra colour saturation confined to the rim (0..4)
edge.bevel_tilt     = 0.5       # bevel normal tilt / rim curvature (0.5..6)
edge.light_height   = 0.2       # light elevation: lower=grazing rim glint, higher=head-on (0.2..2.5)
edge.shadow         = 2.0       # depth dip on the dim cross-diagonal rim (0..2)
edge.cursor_size    = 40        # pointer spotlight radius in px (40..400)
edge.cursor_glow    = 0.0       # pointer spotlight intensity, brightens glass near the cursor (0=off..3)
edge.sheen          = 1.056     # global wet-glass top sheen multiplier (0..3)
edge.grain          = 4.0       # global film-grain multiplier (0..4)
edge.ambient_rim    = 2.0       # how much the all-around lip picks up border light (0..2)
edge.front_spread   = 430.5     # top-left rim wrap % (30 tight .. 500 wide; 100 = neutral)
edge.back_spread    = 341.7     # bottom-right rim wrap % (independent of the top-left)
edge.panel_br_spread = 437.7    # panel/button rim REACH % (100 = s^2; higher reaches further from the corner)
edge.panel_br_smooth = 400.0    # panel/button rim softness % (>100 softer, <100 sharper)
edge.panel_rim_angle = 330.6    # panel/button rim-reach LOCATION deg (0=top 90=right 180=bottom 270=left; 135=bottom-right)
edge.tbl_remove      = 1        # 1 = lift top-right/bottom-left corners (remove their shadow)
edge.tbl_fill        = 2.0      # strength of that corner fill (0..2)
edge.adapt_on        = 0        # 1 = adaptive opacity (brighter backdrop -> more opaque)
edge.adapt_strength  = 0.35     # max opacity boost on a bright backdrop (0..1)
edge.adapt_pivot     = 0.60     # backdrop brightness where the boost is half-applied (0..1)
edge.adapt_soft      = 0.30     # transition softness around the pivot
edge.smooth_refraction = 0      # 1 = smooth/creamy refraction (softer falloff + extra rim blur)
edge.squircle_on     = 0        # 1 = squircle corners (else circular)
edge.squircle_power  = 5.0      # squircle corner exponent (2..8; 2 = circular)
edge.lens_amount     = 1.0      # whole-surface magnify lens (0 = off .. 1)
edge.lens_power      = 4.0      # lens strength/sign (>0 magnify, <0 concave/invert)
edge.lens_a          = 1.505    # lens profile a
edge.lens_b          = 2.020    # lens profile b
edge.lens_c          = 2.143    # lens profile c
edge.lens_d          = 3.214    # lens profile d
edge.glow_weight     = 0.388    # angular edge-glow amplitude (-1..1; 0 = off)
edge.glow_phase      = 1.089    # glow lobe angle (radians)
edge.glow_edge0      = 0.102    # glow rim band start
edge.glow_edge1      = -0.571   # glow rim band end
edge.glow_bias       = 0.0      # glow flat brightness add
edge.glow_anim       = 0.857    # glow phase drift speed (rad/s; >0 sweeps)

# ---- Effects -------------------------------------------------------------
fx.sound            = 1         # UI sound effects 0/1
fx.cursor           = 1         # liquid cursor droplet 0/1
fx.auto_hide        = 0         # auto-hide chrome when idle 0/1
fx.show_fps         = 0         # FPS overlay 0/1
)GLASS";
