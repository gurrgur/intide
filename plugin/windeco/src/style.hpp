#pragma once

#include <string>
#include <cstdint>

namespace windeco
{
/** Straight (non-premultiplied) RGBA color, components in [0, 1]. */
struct rgba_t
{
    double r = 0, g = 0, b = 0, a = 0;

    rgba_t with_alpha(double alpha) const
    {
        return {r, g, b, alpha};
    }

    bool operator ==(const rgba_t& o) const
    {
        return r == o.r && g == o.g && b == o.b && a == o.a;
    }

    bool operator !=(const rgba_t& o) const
    {
        return !(*this == o);
    }
};

rgba_t hex(uint32_t rgb, uint8_t alpha = 0xFF);
rgba_t lerp(const rgba_t& a, const rgba_t& b, double t);
/** Composite @top over the opaque color @bottom. */
rgba_t over(const rgba_t& top, const rgba_t& bottom);

struct shadow_params_t
{
    double sigma    = 0; // logical px
    double offset_y = 0; // logical px
    double alpha    = 0;

    bool operator ==(const shadow_params_t& o) const
    {
        return sigma == o.sigma && offset_y == o.offset_y && alpha == o.alpha;
    }
};

/**
 * Fully resolved look of the decorations, built from the plugin options.
 * All lengths are logical pixels unless noted otherwise.
 */
struct style_t
{
    bool win11 = false;
    bool dark  = false;

    double titlebar_height = 30;
    double maximized_titlebar_height = 23;
    double button_width = 46;
    double corner_radius = 0; // win11: 8
    double outline_radius = 8; // outline-only mode (client-side decorated windows)
    bool outline_shadows  = true;
    int border_px = 1; // physical pixels, Windows draws a 1px frame at every scale
    double resize_border = 7;
    double top_resize_inside = 4; // resize band inside the top of the title bar

    double icon_size = 16;
    double icon_left = 8; // from the outer frame edge
    double text_gap  = 6; // between icon and title
    double text_left_no_icon = 9;

    std::string font = "Segoe UI";
    double font_px   = 12;

    bool show_icon = true;
    bool shadows   = true;
    std::string icon_theme;

    shadow_params_t shadow_active;
    shadow_params_t shadow_inactive;

    int fade_in_ms  = 0;
    int fade_out_ms = 200;

    /* Colors */
    rgba_t titlebar_active, titlebar_inactive;
    rgba_t text_active, text_inactive; // also the caption glyph colors
    rgba_t border_active, border_inactive;

    double button_hover_alpha   = 0x1A / 255.0; // applied to the glyph color
    double button_pressed_alpha = 0x33 / 255.0;

    rgba_t close_hover_bg, close_pressed_bg;
    rgba_t close_hover_fg, close_pressed_fg;

    /* Increases every time the options change. */
    uint64_t serial = 0;
};

/** The current style, rebuilt when an option changes. */
const style_t& current_style();

/** Register a callback which is invoked after the style changed. */
void style_set_changed_callback(void (*cb)());
void style_init();
void style_fini();
}
