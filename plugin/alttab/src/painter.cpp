#include "painter.hpp"
#include "shadow.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayfire/plugins/common/cairo-util.hpp>

namespace alttab
{
namespace
{
/** An ARGB surface for a logical w x h area, with the cairo context scaled to logical units. */
struct canvas_t
{
    cairo_surface_t *surface = nullptr;
    cairo_t *cr = nullptr;
    double width, height;

    canvas_t(double w, double h, float scale) : width(w), height(h)
    {
        int pw = std::max(1, (int)std::ceil(w * scale));
        int ph = std::max(1, (int)std::ceil(h * scale));
        surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
        cr = cairo_create(surface);
        cairo_scale(cr, scale, scale);
    }

    ~canvas_t()
    {
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
    }

    painted_t finish()
    {
        cairo_surface_flush(surface);
        wf::owned_texture_t owned{surface};
        return {owned.get_texture(), width, height};
    }
};


void set_color(cairo_t *cr, const wf::color_t& c)
{
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

PangoLayout *make_layout(cairo_t *cr, const std::string& font, const std::string& text, double width,
    PangoEllipsizeMode ellipsize)
{
    auto layout = pango_cairo_create_layout(cr);
    auto desc   = pango_font_description_from_string(font.c_str());
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(layout, text.c_str(), -1);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_width(layout, std::max(0, (int)(width * PANGO_SCALE)));
    pango_layout_set_ellipsize(layout, ellipsize);
    return layout;
}

wf::color_t badge_color(const std::string& app_id)
{
    // Stable, pleasant color per app.
    static const wf::color_t palette[] = {
        {0.29, 0.56, 0.89, 1}, {0.20, 0.66, 0.55, 1}, {0.85, 0.47, 0.25, 1}, {0.67, 0.39, 0.82, 1},
        {0.85, 0.33, 0.45, 1}, {0.45, 0.62, 0.25, 1}, {0.80, 0.62, 0.15, 1}, {0.40, 0.45, 0.55, 1},
    };
    return palette[std::hash<std::string>{}(app_id) % (sizeof(palette) / sizeof(palette[0]))];
}

void draw_icon(cairo_t *cr, double x, double y, double size, float scale,
    const std::shared_ptr<app_icon_t>& icon, const std::string& app_id)
{
    if (icon)
    {
        // Icons draw in device pixels.
        cairo_save(cr);
        cairo_identity_matrix(cr);
        icon->draw(cr, std::round(x * scale), std::round(y * scale), std::round(size * scale));
        cairo_restore(cr);
        return;
    }

    // Letter badge.
    rounded_rect(cr, x, y, size, size, size * 0.22);
    set_color(cr, badge_color(app_id));
    cairo_fill(cr);

    std::string letter = "?";
    auto dot = app_id.find_last_of('.');
    if ((dot != std::string::npos) && (dot + 1 < app_id.size()))
    {
        letter = std::string(1, (char)std::toupper((unsigned char)app_id[dot + 1]));
    } else if (!app_id.empty())
    {
        letter = std::string(1, (char)std::toupper((unsigned char)app_id[0]));
    }

    auto layout = make_layout(cr, "Sans Bold " + std::to_string(std::max(1, (int)(size * 0.45))), letter,
        size, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    int lw, lh;
    pango_layout_get_pixel_size(layout, &lw, &lh);
    cairo_move_to(cr, x, y + (size - lh) / 2);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}
}

painted_t paint_panel_uncached(double w, double h, float scale, const theme_t& t);

painted_t paint_panel(double w, double h, float scale, const theme_t& t)
{
    // Alt+Tab usually opens with the same panel as last time: reuse its texture.
    static std::vector<double> last_key;
    static painted_t last;
    std::vector<double> key{w, h, scale, t.panel_radius, t.shadow, t.panel.r, t.panel.g, t.panel.b,
        t.panel.a, t.border.r, t.border.g, t.border.b, t.border.a};
    if ((key == last_key) && last.tex)
    {
        return last;
    }

    last = paint_panel_uncached(w, h, scale, t);
    last_key = std::move(key);
    return last;
}

painted_t paint_panel_uncached(double w, double h, float scale, const theme_t& t)
{
    const double s = std::max(0.0, t.shadow);
    canvas_t c{w + 2 * s, h + 2 * s, scale};

    if (s > 0)
    {
        // Shadow: blurred alpha of the panel shape, a bit lower than the panel.
        int pw = cairo_image_surface_get_width(c.surface), ph = cairo_image_surface_get_height(c.surface);
        auto mask = shadow_mask(pw, ph, scale, s, w, h, t.panel_radius);

        cairo_set_source_rgba(c.cr, 0, 0, 0, 0.45);
        cairo_save(c.cr);
        cairo_identity_matrix(c.cr);
        cairo_mask_surface(c.cr, mask, 0, 0);
        cairo_restore(c.cr);
        cairo_surface_destroy(mask);

        // Nothing of the shadow under the (translucent) panel itself.
        cairo_save(c.cr);
        cairo_set_operator(c.cr, CAIRO_OPERATOR_CLEAR);
        rounded_rect(c.cr, s, s, w, h, t.panel_radius);
        cairo_fill(c.cr);
        cairo_restore(c.cr);
    }

    rounded_rect(c.cr, s, s, w, h, t.panel_radius);
    set_color(c.cr, t.panel);
    cairo_fill(c.cr);

    if (t.border.a > 0)
    {
        rounded_rect(c.cr, s + 0.5, s + 0.5, w - 1, h - 1, t.panel_radius - 0.5);
        set_color(c.cr, t.border);
        cairo_set_line_width(c.cr, 1);
        cairo_stroke(c.cr);
    }

    return c.finish();
}

painted_t paint_selection(double w, double h, float scale, const theme_t& t)
{
    canvas_t c{w, h, scale};
    rounded_rect(c.cr, 0, 0, w, h, t.tile_radius);
    set_color(c.cr, t.selection_fill);
    cairo_fill(c.cr);

    if ((t.selection_width > 0) && (t.selection_border.a > 0))
    {
        const double bw = t.selection_width;
        rounded_rect(c.cr, bw / 2, bw / 2, w - bw, h - bw, t.tile_radius - bw / 2);
        set_color(c.cr, t.selection_border);
        cairo_set_line_width(c.cr, bw);
        cairo_stroke(c.cr);
    }

    return c.finish();
}

painted_t paint_header(double w, double h, float scale, const theme_t& t,
    const std::shared_ptr<app_icon_t>& icon, const std::string& app_id, const std::string& title,
    double reserve_right)
{
    canvas_t c{w, h, scale};
    const double icon_size = std::min(20.0, h - 6);
    const double iy = std::round((h - icon_size) / 2);
    draw_icon(c.cr, 2, iy, icon_size, scale, icon, app_id);

    const double tx = 2 + icon_size + 8;
    const double tw = w - tx - reserve_right - 2;
    if (tw > 8)
    {
        auto layout = make_layout(c.cr, t.font, title, tw, PANGO_ELLIPSIZE_END);
        int lw, lh;
        pango_layout_get_pixel_size(layout, &lw, &lh);
        cairo_move_to(c.cr, tx, (h - lh) / 2);
        set_color(c.cr, t.text);
        pango_cairo_show_layout(c.cr, layout);
        g_object_unref(layout);
    }

    return c.finish();
}

painted_t paint_icon(double size, float scale, const std::shared_ptr<app_icon_t>& icon,
    const std::string& app_id)
{
    canvas_t c{size, size, scale};
    draw_icon(c.cr, 0, 0, size, scale, icon, app_id);
    return c.finish();
}

painted_t paint_label(double w, double h, float scale, const theme_t& t, const std::string& title)
{
    canvas_t c{w, h, scale};
    auto desc = pango_font_description_from_string(t.font.c_str());
    // A bit bigger than the tile titles: this is the only text in icon mode.
    if (pango_font_description_get_size(desc) > 0)
    {
        pango_font_description_set_size(desc, pango_font_description_get_size(desc) * 1.2);
    }

    auto font = pango_font_description_to_string(desc);
    pango_font_description_free(desc);
    auto layout = make_layout(c.cr, font, title, w - 16, PANGO_ELLIPSIZE_MIDDLE);
    g_free(font);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    int lw, lh;
    pango_layout_get_pixel_size(layout, &lw, &lh);
    cairo_move_to(c.cr, 8, (h - lh) / 2);
    set_color(c.cr, t.text);
    pango_cairo_show_layout(c.cr, layout);
    g_object_unref(layout);
    return c.finish();
}

painted_t paint_close_button(double size, float scale, bool hover)
{
    canvas_t c{size, size, scale};
    cairo_arc(c.cr, size / 2, size / 2, size / 2, 0, 2 * M_PI);
    if (hover)
    {
        cairo_set_source_rgba(c.cr, 0.80, 0.20, 0.20, 1.0);
    } else
    {
        cairo_set_source_rgba(c.cr, 1, 1, 1, 0.14);
    }

    cairo_fill(c.cr);

    const double k = size * 0.18;
    cairo_set_line_width(c.cr, std::max(1.2, size / 14));
    cairo_set_line_cap(c.cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_source_rgba(c.cr, 1, 1, 1, 0.95);
    cairo_move_to(c.cr, size / 2 - k, size / 2 - k);
    cairo_line_to(c.cr, size / 2 + k, size / 2 + k);
    cairo_move_to(c.cr, size / 2 + k, size / 2 - k);
    cairo_line_to(c.cr, size / 2 - k, size / 2 + k);
    cairo_stroke(c.cr);
    return c.finish();
}
}
