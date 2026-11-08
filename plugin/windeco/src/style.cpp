#include "style.hpp"
#include "darkmode.hpp"

#include <memory>
#include <algorithm>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/config/types.hpp>
#include <wayfire/debug.hpp>

namespace windeco
{
rgba_t hex(uint32_t rgb, uint8_t alpha)
{
    return {
        ((rgb >> 16) & 0xFF) / 255.0,
        ((rgb >> 8) & 0xFF) / 255.0,
        (rgb & 0xFF) / 255.0,
        alpha / 255.0,
    };
}

rgba_t lerp(const rgba_t& a, const rgba_t& b, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

rgba_t over(const rgba_t& top, const rgba_t& bottom)
{
    return {
        top.r * top.a + bottom.r * (1 - top.a),
        top.g * top.a + bottom.g * (1 - top.a),
        top.b * top.a + bottom.b * (1 - top.a),
        1.0,
    };
}

namespace
{
struct options_t
{
    wf::option_wrapper_t<std::string> style{"windeco/style"};
    wf::option_wrapper_t<std::string> theme{"windeco/theme"};
    wf::option_wrapper_t<bool> accent_titlebar{"windeco/accent_titlebar"};
    wf::option_wrapper_t<wf::color_t> accent_color{"windeco/accent_color"};
    wf::option_wrapper_t<std::string> font{"windeco/font"};
    wf::option_wrapper_t<double> font_size{"windeco/font_size"};
    wf::option_wrapper_t<bool> show_icon{"windeco/show_icon"};
    wf::option_wrapper_t<std::string> icon_theme{"windeco/icon_theme"};
    wf::option_wrapper_t<bool> shadows{"windeco/shadows"};
    wf::option_wrapper_t<double> outline_radius{"windeco/outline_radius"};
    wf::option_wrapper_t<bool> outline_shadows{"windeco/outline_shadows"};
    wf::option_wrapper_t<int> titlebar_height{"windeco/titlebar_height"};
    wf::option_wrapper_t<int> maximized_titlebar_height{"windeco/maximized_titlebar_height"};
    wf::option_wrapper_t<int> button_width{"windeco/button_width"};
    wf::option_wrapper_t<int> resize_border{"windeco/resize_border"};
    wf::option_wrapper_t<int> hover_fade_in{"windeco/hover_fade_in"};
    wf::option_wrapper_t<int> hover_fade_out{"windeco/hover_fade_out"};
    wf::option_wrapper_t<std::string> active_titlebar_color{"windeco/active_titlebar_color"};
    wf::option_wrapper_t<std::string> inactive_titlebar_color{"windeco/inactive_titlebar_color"};
    wf::option_wrapper_t<std::string> active_border_color{"windeco/active_border_color"};
    wf::option_wrapper_t<std::string> inactive_border_color{"windeco/inactive_border_color"};
};

std::unique_ptr<options_t> opts;
style_t style;
uint64_t serial_counter = 0;
void (*changed_cb)() = nullptr;

rgba_t from_wf(const wf::color_t& c)
{
    return {c.r, c.g, c.b, c.a};
}

/* The same black/white decision Windows makes for caption text (see Chromium's
 * GetCaptionForegroundColor). */
rgba_t caption_foreground_for(const rgba_t& bg)
{
    const double luma = 0.25 * bg.r * 255 + 0.625 * bg.g * 255 + 0.125 * bg.b * 255;
    return (luma <= 128.0) ? hex(0xFFFFFF) : hex(0x000000);
}

void apply_override(rgba_t& target, const std::string& value)
{
    if (value.empty())
    {
        return;
    }

    if (auto c = wf::option_type::from_string<wf::color_t>(value))
    {
        target = from_wf(*c);
    } else
    {
        LOGW("windeco: cannot parse color '", value, "'");
    }
}

void rebuild()
{
    style_t s;
    s.win11 = ((std::string)opts->style == "win11");
    const std::string theme = opts->theme;
    s.dark = (theme == "dark") || ((theme == "auto") && darkmode_is_dark());

    s.titlebar_height = std::max(16, (int)opts->titlebar_height);
    s.maximized_titlebar_height = std::max(16, (int)opts->maximized_titlebar_height);
    s.button_width  = std::max(16, (int)opts->button_width);
    s.resize_border = std::max(0, (int)opts->resize_border);
    s.font      = opts->font;
    s.font_px   = std::max(4.0, (double)opts->font_size) * 96.0 / 72.0;
    s.show_icon = opts->show_icon;
    s.icon_theme = opts->icon_theme;
    s.shadows    = opts->shadows;
    s.outline_radius  = std::max(0.0, (double)opts->outline_radius);
    s.outline_shadows = opts->outline_shadows;

    if (!s.win11)
    {
        /* Windows 10 (1809+) DWM frame. Values match Chromium's native frame
         * emulation, which was tuned against the real thing. */
        s.corner_radius = 0;
        s.titlebar_active   = s.dark ? hex(0x000000) : hex(0xFFFFFF);
        s.titlebar_inactive = s.dark ? hex(0x2B2B2B) : hex(0xFFFFFF);
        s.border_active     = hex(0x262626, 0xA8);
        s.border_inactive   = hex(0x555555, 0x80);
        s.close_hover_bg    = hex(0xE81123);
        s.close_pressed_bg  = hex(0xF1707A);
        s.close_hover_fg    = hex(0xFFFFFF);
        s.close_pressed_fg  = hex(0xFFFFFF);
        s.shadow_active     = {8.0, 3.0, 0.50};
        s.shadow_inactive   = {6.0, 2.0, 0.30};
        s.fade_in_ms  = 0;
        s.fade_out_ms = 200;
    } else
    {
        /* Windows 11 DWM frame: 8px rounded corners, thin outline, larger
         * and softer shadow, #C42B1C close button. */
        s.corner_radius     = 8;
        s.titlebar_active   = s.dark ? hex(0x202020) : hex(0xFFFFFF);
        s.titlebar_inactive = s.dark ? hex(0x2B2B2B) : hex(0xF3F3F3);
        s.border_active     = s.dark ? hex(0x5A5A5A, 0xC0) : hex(0x262626, 0x5C);
        s.border_inactive   = s.dark ? hex(0x545454, 0xB4) : hex(0x363636, 0x55);
        s.close_hover_bg    = hex(0xC42B1C);
        s.close_pressed_bg  = hex(0xC42B1C, 0xE6);
        s.close_hover_fg    = hex(0xFFFFFF);
        s.close_pressed_fg  = hex(0xFFFFFF, 0xB3);
        s.shadow_active     = {14.0, 8.0, 0.37};
        s.shadow_inactive   = {8.0, 4.0, 0.25};
        s.fade_in_ms  = 150;
        s.fade_out_ms = 150;
    }

    if (opts->accent_titlebar)
    {
        s.titlebar_active = from_wf(opts->accent_color).with_alpha(1.0);
        s.border_active   = from_wf(opts->accent_color).with_alpha(1.0);
    }

    apply_override(s.titlebar_active, opts->active_titlebar_color);
    apply_override(s.titlebar_inactive, opts->inactive_titlebar_color);
    apply_override(s.border_active, opts->active_border_color);
    apply_override(s.border_inactive, opts->inactive_border_color);
    s.titlebar_active.a   = 1.0; // the caption is always opaque
    s.titlebar_inactive.a = 1.0;

    s.text_active   = caption_foreground_for(s.titlebar_active);
    s.text_inactive = caption_foreground_for(s.titlebar_inactive).with_alpha(0x66 / 255.0);

    if ((int)opts->hover_fade_in >= 0)
    {
        s.fade_in_ms = opts->hover_fade_in;
    }

    if ((int)opts->hover_fade_out >= 0)
    {
        s.fade_out_ms = opts->hover_fade_out;
    }

    s.serial = ++serial_counter;
    style    = s;
}

void on_option_changed()
{
    rebuild();
    if (changed_cb)
    {
        changed_cb();
    }
}
}

const style_t& current_style()
{
    return style;
}

void style_set_changed_callback(void (*cb)())
{
    changed_cb = cb;
}

void style_init()
{
    opts = std::make_unique<options_t>();
    opts->style.set_callback(on_option_changed);
    opts->theme.set_callback(on_option_changed);
    opts->accent_titlebar.set_callback(on_option_changed);
    opts->accent_color.set_callback(on_option_changed);
    opts->font.set_callback(on_option_changed);
    opts->font_size.set_callback(on_option_changed);
    opts->show_icon.set_callback(on_option_changed);
    opts->icon_theme.set_callback(on_option_changed);
    opts->shadows.set_callback(on_option_changed);
    opts->outline_radius.set_callback(on_option_changed);
    opts->outline_shadows.set_callback(on_option_changed);
    opts->titlebar_height.set_callback(on_option_changed);
    opts->maximized_titlebar_height.set_callback(on_option_changed);
    opts->button_width.set_callback(on_option_changed);
    opts->resize_border.set_callback(on_option_changed);
    opts->hover_fade_in.set_callback(on_option_changed);
    opts->hover_fade_out.set_callback(on_option_changed);
    opts->active_titlebar_color.set_callback(on_option_changed);
    opts->inactive_titlebar_color.set_callback(on_option_changed);
    opts->active_border_color.set_callback(on_option_changed);
    opts->inactive_border_color.set_callback(on_option_changed);

    /* theme = auto: follow the desktop's dark mode. */
    darkmode_start([] (bool)
    {
        if (opts && ((std::string)opts->theme == "auto"))
        {
            on_option_changed();
        }
    });
    rebuild();
}

void style_fini()
{
    darkmode_stop();
    opts.reset();
    changed_cb = nullptr;
}
}
