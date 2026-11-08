#include "painter.hpp"

#include <algorithm>
#include <cmath>
#include <vector>
#include <pango/pangocairo.h>

namespace windeco
{
namespace
{
int px(double logical, double scale)
{
    return (int)std::lround(logical * scale);
}

void set_color(cairo_t *cr, const rgba_t& c)
{
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

/**
 * Rounded rectangle path. Only the corners selected by the flags are rounded.
 */
void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r,
    bool tl = true, bool tr = true, bool br = true, bool bl = true)
{
    r = std::max(0.0, std::min(r, std::min(w, h) / 2));
    cairo_new_sub_path(cr);
    if (tr && (r > 0))
    {
        cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    } else
    {
        cairo_move_to(cr, x + w, y);
    }

    if (br && (r > 0))
    {
        cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    } else
    {
        cairo_line_to(cr, x + w, y + h);
    }

    if (bl && (r > 0))
    {
        cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    } else
    {
        cairo_line_to(cr, x, y + h);
    }

    if (tl && (r > 0))
    {
        cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    } else
    {
        cairo_line_to(cr, x, y);
    }

    cairo_close_path(cr);
}

cairo_surface_t *new_surface(int w, int h)
{
    return cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::max(1, w), std::max(1, h));
}

/**
 * Paint the frame ring (border) and the area inside of it, for the part of the
 * frame which is covered by the current surface. @ox, @oy is the position of
 * the frame relative to the surface origin.
 */
void paint_frame_shape(cairo_t *cr, const px_layout_t& l, double ox, double oy,
    const rgba_t& border, const rgba_t *fill)
{
    const auto& f = l.frame;
    const double R  = l.radius;
    const double bw = std::max(l.bl, l.br);
    const double ri = std::max(0.0, R - bw);

    cairo_save(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    rounded_rect(cr, ox, oy, f.w, f.h, R);
    rounded_rect(cr, ox + l.bl, oy + l.bt, f.w - l.bl - l.br, f.h - l.bt - l.bb, ri);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_color(cr, border);
    cairo_fill(cr);

    if (fill)
    {
        /* DEST_OVER keeps the border exactly as drawn where it fully covers,
         * and blends the anti-aliased inner edge with the fill. */
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        rounded_rect(cr, ox + l.bl, oy + l.bt, f.w - l.bl - l.br, f.h - l.bt - l.bb, ri);
        cairo_set_operator(cr, CAIRO_OPERATOR_DEST_OVER);
        set_color(cr, *fill);
        cairo_fill(cr);
    }

    cairo_restore(cr);
}

/** Windows' generic application icon, drawn on the pixel grid. */
void paint_generic_icon(cairo_t *cr, const ibox_t& box, double scale)
{
    const int one = std::max(1, (int)std::floor(scale));
    const int inset = std::max(1, px(1, scale));
    ibox_t w{box.x + inset, box.y + px(2, scale), box.w - 2 * inset, box.h - px(4, scale)};
    set_color(cr, hex(0x6D6D6D));
    cairo_rectangle(cr, w.x, w.y, w.w, w.h);
    cairo_fill(cr);
    set_color(cr, hex(0xFFFFFF));
    cairo_rectangle(cr, w.x + one, w.y + one, w.w - 2 * one, w.h - 2 * one);
    cairo_fill(cr);
    set_color(cr, hex(0x0078D7));
    cairo_rectangle(cr, w.x + one, w.y + one, w.w - 2 * one, std::max(one, px(3, scale)));
    cairo_fill(cr);
}

/* ---- caption glyphs, ported from Chromium's Windows 10/11 icon painters ---- */

/** Fill a rectangle outline of the given stroke, kept inside @r (pixel exact). */
void outline_rect_px(cairo_t *cr, double x, double y, double w, double h, double stroke)
{
    cairo_save(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, x, y, w, h);
    cairo_rectangle(cr, x + stroke, y + stroke, w - 2 * stroke, h - 2 * stroke);
    cairo_fill(cr);
    cairo_restore(cr);
}

void paint_glyph(cairo_t *cr, const style_t& style, button_kind_t kind, const ibox_t& button,
    double scale, const rgba_t& color, bool close_hovered)
{
    const int size   = (int)std::lround(10 * scale);
    const int stroke = std::max(1, (int)std::lround(scale));
    /* gfx::Rect::ClampToCenteredSize */
    const int sx = button.x + (button.w - size) / 2;
    const int sy = button.y + (button.h - size) / 2;

    set_color(cr, color);
    switch (kind)
    {
      case BUTTON_MINIMIZE:
      {
        /* A horizontal line through the center, non anti-aliased. */
        const int cy = sy + size / 2;
        const int y0 = cy - stroke / 2;
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
        cairo_rectangle(cr, sx, y0, size, stroke);
        cairo_fill(cr);
        break;
      }

      case BUTTON_MAXIMIZE:
        if (!style.win11)
        {
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
            outline_rect_px(cr, sx, sy, size, size, stroke);
        } else
        {
            const double r = std::floor(1.5 * scale);
            const double h = stroke / 2.0;
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);
            cairo_set_line_width(cr, stroke);
            rounded_rect(cr, sx + h, sy + h, size - stroke, size - stroke, r);
            cairo_stroke(cr);
        }

        break;

      case BUTTON_RESTORE:
        if (!style.win11)
        {
            const int sep = (int)std::floor(2 * scale);
            /* Front square: bottom left. */
            ibox_t front{sx, sy + sep, size - sep, size - sep};
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
            outline_rect_px(cr, front.x, front.y, front.w, front.h, stroke);

            /* Back square: top right, only where it is not covered by the front one. */
            cairo_save(cr);
            cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_rectangle(cr, button.x, button.y, button.w, button.h);
            cairo_rectangle(cr, front.x, front.y, front.w, front.h);
            cairo_clip(cr);
            outline_rect_px(cr, front.x + sep, front.y - sep, front.w, front.h, stroke);
            cairo_restore(cr);
        } else
        {
            const double sep = 2.0 * scale;
            const double rr  = std::floor(1.5 * scale);
            const double top_rr = 2 * rr;
            const double h = stroke / 2.0;
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);
            cairo_set_line_width(cr, stroke);

            /* Bottom ("in front") rounded square. */
            double fx = sx + h, fy = sy + h + sep;
            double fw = size - stroke - sep, fh = size - stroke - sep;
            rounded_rect(cr, fx, fy, fw, fh, rr);
            cairo_stroke(cr);

            /* Top ("behind") square, clipped to outside of the front one grown by
             * (sep - stroke/2), with a larger upper-right radius. */
            const double grow = sep - h;
            cairo_save(cr);
            cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_rectangle(cr, button.x, button.y, button.w, button.h);
            rounded_rect(cr, fx - grow, fy - grow, fw + 2 * grow, fh + 2 * grow, rr + grow);
            cairo_clip(cr);
            cairo_new_path(cr);
            double bx = fx + sep, by = fy - sep;
            /* Rounded rect with a bigger upper-right corner. */
            cairo_new_sub_path(cr);
            cairo_arc(cr, bx + fw - top_rr, by + top_rr, top_rr, -M_PI / 2, 0);
            cairo_arc(cr, bx + fw - rr, by + fh - rr, rr, 0, M_PI / 2);
            cairo_arc(cr, bx + rr, by + fh - rr, rr, M_PI / 2, M_PI);
            cairo_arc(cr, bx + rr, by + rr, rr, M_PI, 3 * M_PI / 2);
            cairo_close_path(cr);
            cairo_stroke(cr);
            cairo_restore(cr);
        }

        break;

      case BUTTON_CLOSE:
      {
        /* Anti-aliased X from corner to corner of the symbol square, with a
         * small halo like the native glyph. */
        const double halo = stroke * (close_hovered ? 0.1 : 0.05);
        cairo_save(cr);
        cairo_rectangle(cr, sx, sy, size, size);
        cairo_clip(cr);
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);
        cairo_set_line_width(cr, stroke + halo);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_move_to(cr, sx, sy);
        cairo_line_to(cr, sx + size, sy + size);
        cairo_move_to(cr, sx + size, sy);
        cairo_line_to(cr, sx, sy + size);
        cairo_stroke(cr);
        cairo_restore(cr);
        break;
      }
    }

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
}
}

margins_t compute_margins(const style_t& style, double scale, const frame_state_t& state)
{
    if (state.outline)
    {
        /* The outline is drawn around the client, which keeps the whole geometry. */
        return {0, 0, 0, 0};
    }

    const int b = state.maximized ? 0 : style.border_px;
    const int caption = px(state.maximized ? style.maximized_titlebar_height : style.titlebar_height, scale);
    if (state.maximized)
    {
        /* Whole logical pixels, so that a maximized client exactly fills the output. */
        return {0, 0, std::max(1.0, std::round(caption / scale)), 0};
    }

    return {b / scale, b / scale, (b + caption) / scale, b / scale};
}

px_layout_t compute_layout(const style_t& style, double scale, int cw, int ch, const frame_state_t& state,
    int caption_px)
{
    px_layout_t l;
    l.scale = scale;
    l.cw    = cw;
    l.ch    = ch;

    const int b = state.maximized ? 0 : style.border_px;
    l.bl = l.br = l.bt = l.bb = b;
    l.caption = px(state.maximized ? style.maximized_titlebar_height : style.titlebar_height, scale);
    if ((caption_px > 0) && (std::abs(caption_px - l.caption) <= 2))
    {
        l.caption = caption_px;
    }

    l.radius  = (state.tiled || state.maximized) ? 0 : px(style.corner_radius, scale);
    if (state.outline)
    {
        l.outline = true;
        l.caption = 0;
        l.radius  = (state.tiled || state.maximized) ? 0 : px(style.outline_radius, scale);
        l.radius  = std::min(l.radius, std::min(cw + l.bl + l.br, ch + l.bt + l.bb) / 2);
        l.frame    = {-l.bl, -l.bt, cw + l.bl + l.br, ch + l.bt + l.bb};
        l.titlebar = {l.frame.x, l.frame.y, l.frame.w, l.bt};
        return l;
    }


    l.frame    = {-l.bl, -(l.caption + l.bt), cw + l.bl + l.br, ch + l.caption + l.bt + l.bb};
    l.titlebar = {l.frame.x, l.frame.y, l.frame.w, l.caption + l.bt};

    /* Caption buttons, right aligned inside the border, below the top border. */
    const int bw = px(style.button_width, scale);
    int x = l.frame.right() - l.br;
    auto add_button = [&] (button_kind_t kind, bool enabled)
    {
        x -= bw;
        l.buttons.push_back({kind, {x, -l.caption, bw, l.caption}, enabled});
    };

    add_button(BUTTON_CLOSE, true);
    if (state.has_maximize)
    {
        add_button(state.maximized ? BUTTON_RESTORE : BUTTON_MAXIMIZE, state.maximize_enabled);
    }

    if (state.has_minimize)
    {
        add_button(BUTTON_MINIMIZE, true);
    }

    std::reverse(l.buttons.begin(), l.buttons.end());
    const int buttons_left = x;

    int text_x;
    if (style.show_icon)
    {
        const int isz = px(style.icon_size, scale);
        l.icon = {l.frame.x + px(style.icon_left, scale), -l.caption + (l.caption - isz) / 2, isz, isz};
        text_x = l.icon.right() + px(style.text_gap, scale);
    } else
    {
        text_x = l.frame.x + px(style.text_left_no_icon, scale);
    }

    l.text = {text_x, -l.caption, std::max(0, buttons_left - px(4, scale) - text_x), l.caption};
    return l;
}

cairo_surface_t *paint_titlebar(const style_t& style, const px_layout_t& l, bool active,
    const std::string& title, const std::shared_ptr<app_icon_t>& icon)
{
    const auto& tb = l.titlebar;
    auto surface   = new_surface(tb.w, tb.h);
    auto cr = cairo_create(surface);

    /* Coordinates: titlebar-local, i.e. client relative minus titlebar origin. */
    const int ox = -tb.x, oy = -tb.y;
    const rgba_t bg     = active ? style.titlebar_active : style.titlebar_inactive;
    const rgba_t border = active ? style.border_active : style.border_inactive;

    /* The caption buttons paint their own part of the frame (see paint_button()),
     * so that their hover background meets the rounded outline without seams. */
    cairo_save(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, 0, 0, tb.w, tb.h);
    for (auto& b : l.buttons)
    {
        auto bb = b.box.translated(ox, oy);
        cairo_rectangle(cr, bb.x, bb.y, bb.w, bb.h);
    }

    cairo_clip(cr);
    paint_frame_shape(cr, l, l.frame.x + ox, l.frame.y + oy, border, &bg);
    cairo_restore(cr);

    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Application icon */
    if (!l.icon.empty())
    {
        auto ib = l.icon.translated(ox, oy);
        if (icon)
        {
            cairo_save(cr);
            cairo_rectangle(cr, ib.x, ib.y, ib.w, ib.h);
            cairo_clip(cr);
            icon->draw(cr, ib.x, ib.y, ib.w);
            cairo_restore(cr);
        } else
        {
            paint_generic_icon(cr, ib, l.scale);
        }
    }

    /* Title */
    auto text_box = l.text.translated(ox, oy);
    if (!title.empty() && (text_box.w > 0))
    {
        PangoLayout *layout = pango_cairo_create_layout(cr);
        auto fo = cairo_font_options_create();
        cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
        cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
        pango_cairo_context_set_font_options(pango_layout_get_context(layout), fo);
        pango_layout_context_changed(layout);
        cairo_font_options_destroy(fo);

        PangoFontDescription *font = pango_font_description_from_string(style.font.c_str());
        pango_font_description_set_absolute_size(font, style.font_px * l.scale * PANGO_SCALE);
        pango_layout_set_font_description(layout, font);
        pango_font_description_free(font);

        pango_layout_set_text(layout, title.c_str(), -1);
        pango_layout_set_single_paragraph_mode(layout, TRUE);
        pango_layout_set_width(layout, text_box.w * PANGO_SCALE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);

        PangoRectangle logical;
        pango_layout_get_pixel_extents(layout, nullptr, &logical);
        /* Integer pixel position keeps the glyphs on the grid. */
        const int ty = text_box.y + (int)std::floor((text_box.h - logical.height) / 2.0);

        cairo_save(cr);
        cairo_rectangle(cr, text_box.x, text_box.y, text_box.w, text_box.h);
        cairo_clip(cr);
        set_color(cr, active ? style.text_active : style.text_inactive);
        cairo_move_to(cr, text_box.x, ty);
        pango_cairo_show_layout(cr, layout);
        cairo_restore(cr);
        g_object_unref(layout);
    }

    cairo_destroy(cr);
    cairo_surface_flush(surface);
    return surface;
}

cairo_surface_t *paint_button(const style_t& style, const px_layout_t& l, size_t index,
    bool active, double hover, bool pressed)
{
    const auto& btn = l.buttons[index];
    auto surface    = new_surface(btn.box.w, btn.box.h);
    auto cr = cairo_create(surface);
    const int ox = -btn.box.x, oy = -btn.box.y;
    const ibox_t local{0, 0, btn.box.w, btn.box.h};

    if (!btn.enabled)
    {
        hover   = 0;
        pressed = false;
    }

    /* Glyph base color: black or white depending on the caption color. */
    const rgba_t base = (active ? style.text_active : style.text_inactive).with_alpha(1.0);
    const bool is_close = (btn.kind == BUTTON_CLOSE);

    /* Hover/press background over the caption color. */
    rgba_t bg{0, 0, 0, 0};
    if (is_close)
    {
        bg = pressed ? style.close_pressed_bg : style.close_hover_bg.with_alpha(style.close_hover_bg.a * hover);
    } else
    {
        bg = base.with_alpha(pressed ? style.button_pressed_alpha : style.button_hover_alpha * hover);
    }

    /* Our piece of the frame: outline plus the (hovered) caption background. */
    const rgba_t caption = active ? style.titlebar_active : style.titlebar_inactive;
    const rgba_t fill    = over(bg, caption);
    paint_frame_shape(cr, l, l.frame.x + ox, l.frame.y + oy,
        active ? style.border_active : style.border_inactive, &fill);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Glyph color, following Chromium's WindowsCaptionButton::PaintSymbol(). */
    rgba_t fg = base;
    if (!btn.enabled || (!active && (hover <= 0) && !pressed))
    {
        fg = base.with_alpha(style.text_inactive.a);
    } else if (is_close && pressed)
    {
        fg = style.close_pressed_fg;
    } else if (is_close)
    {
        fg = lerp(base, style.close_hover_fg, hover);
    }

    if (!active && !is_close && (hover > 0) && !pressed)
    {
        fg = lerp(base.with_alpha(style.text_inactive.a), base, hover);
    }

    paint_glyph(cr, style, btn.kind, local, l.scale, fg, is_close && (hover >= 1.0 || pressed));

    cairo_destroy(cr);
    cairo_surface_flush(surface);
    return surface;
}

ibox_t corner_box(const px_layout_t& l, bool right, bool top)
{
    const int R = l.radius;
    return {right ? l.frame.right() - R : l.frame.x, top ? l.frame.y : l.frame.bottom() - R, R, R};
}

cairo_surface_t *paint_corner(const style_t& style, const px_layout_t& l, bool right, bool top, bool active)
{
    auto box     = corner_box(l, right, top);
    auto surface = new_surface(box.w, box.h);
    auto cr = cairo_create(surface);
    paint_frame_shape(cr, l, l.frame.x - box.x, l.frame.y - box.y,
        active ? style.border_active : style.border_inactive, nullptr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    return surface;
}

std::vector<corner_pixel_t> client_corner_pixels(const px_layout_t& l)
{
    std::vector<corner_pixel_t> result;
    const int R = l.radius;
    const int b = std::max(l.bl, l.bb);
    if ((R <= 0) || (l.cw <= 0) || (l.ch <= 0))
    {
        return result;
    }

    /* The inner edge of the outline: concentric with the outer arc, radius R - b. */
    const double ri  = R - b;
    const double cy  = l.frame.bottom() - R;
    const double cyt = l.frame.y + R; // top corners, outline mode only
    const double cxl = l.frame.x + R;
    const double cxr = l.frame.right() - R;

    auto inside = [&] (double x, double y)
    {
        double ccy;
        if (y > cy)
        {
            ccy = cy;
        } else if (l.outline && (y < cyt))
        {
            ccy = cyt;
        } else
        {
            return true;
        }

        if (x < cxl)
        {
            return std::hypot(x - cxl, y - ccy) <= ri;
        }

        if (x > cxr)
        {
            return std::hypot(x - cxr, y - ccy) <= ri;
        }

        return true;
    };

    constexpr int SS = 16; // supersampling per axis
    auto coverage = [&] (int i, int j)
    {
        int hits = 0;
        for (int sy = 0; sy < SS; sy++)
        {
            for (int sx = 0; sx < SS; sx++)
            {
                hits += inside(i + (sx + 0.5) / SS, j + (sy + 0.5) / SS);
            }
        }

        return (float)hits / (SS * SS);
    };

    const int y0 = std::max(0, (int)std::floor(cy));
    const int yt = l.outline ? std::min(l.ch, (int)std::ceil(cyt)) : 0; // rows [0, yt) are in the top corners
    const int xl = std::min(l.cw, (int)std::ceil(cxl));
    const int xr = std::max(0, (int)std::floor(cxr));
    for (int j = 0; j < l.ch; j++)
    {
        if ((j >= yt) && (j < y0))
        {
            j = y0 - 1;
            continue;
        }

        for (int i = 0; i < xl; i++)
        {
            float c = coverage(i, j);
            if (c < 1.0f)
            {
                result.push_back({i, j, c});
            }
        }

        for (int i = std::max(xr, xl); i < l.cw; i++)
        {
            float c = coverage(i, j);
            if (c < 1.0f)
            {
                result.push_back({i, j, c});
            }
        }
    }

    return result;
}

shadow_image_t::~shadow_image_t()
{
    if (surface)
    {
        cairo_surface_destroy(surface);
    }
}

namespace
{
/* Three box blurs approximate a gaussian (W. Jarosz / I. Kuckir). */
std::vector<int> boxes_for_gauss(double sigma, int n)
{
    double w_ideal = std::sqrt((12 * sigma * sigma / n) + 1);
    int wl = (int)std::floor(w_ideal);
    if (wl % 2 == 0)
    {
        wl--;
    }

    int wu = wl + 2;
    double m_ideal = (12 * sigma * sigma - n * wl * wl - 4 * n * wl - 3 * n) / (-4.0 * wl - 4);
    int m = (int)std::lround(m_ideal);
    std::vector<int> sizes;
    for (int i = 0; i < n; i++)
    {
        sizes.push_back(i < m ? wl : wu);
    }

    return sizes;
}

void box_blur_h(std::vector<float>& src, std::vector<float>& dst, int w, int h, int r)
{
    const float iarr = 1.0f / (r + r + 1);
    for (int y = 0; y < h; y++)
    {
        float acc = 0;
        auto at   = [&] (int x) { return src[y * w + std::clamp(x, 0, w - 1)]; };
        for (int x = -r - 1; x < r; x++)
        {
            acc += at(x);
        }

        for (int x = 0; x < w; x++)
        {
            acc += at(x + r) - at(x - r - 1);
            dst[y * w + x] = acc * iarr;
        }
    }
}

void box_blur_v(std::vector<float>& src, std::vector<float>& dst, int w, int h, int r)
{
    const float iarr = 1.0f / (r + r + 1);
    for (int x = 0; x < w; x++)
    {
        float acc = 0;
        auto at   = [&] (int y) { return src[std::clamp(y, 0, h - 1) * w + x]; };
        for (int y = -r - 1; y < r; y++)
        {
            acc += at(y);
        }

        for (int y = 0; y < h; y++)
        {
            acc += at(y + r) - at(y - r - 1);
            dst[y * w + x] = acc * iarr;
        }
    }
}
}

std::unique_ptr<shadow_image_t> build_shadow(const shadow_params_t& p, double scale, int radius_px)
{
    auto img = std::make_unique<shadow_image_t>();
    const double sigma = p.sigma * scale;
    const double oy    = std::round(p.offset_y * scale);
    img->extent = (int)std::ceil(3 * sigma + std::abs(oy)) + 1;
    img->core   = std::max(3, radius_px + 2);
    const int fc = 2 * img->core + 1;
    const int n  = fc + 2 * img->extent;
    const int E  = img->extent;

    /* Shape mask */
    auto mask = cairo_image_surface_create(CAIRO_FORMAT_A8, n, n);
    auto cr   = cairo_create(mask);
    rounded_rect(cr, E, E + oy, fc, fc, radius_px);
    cairo_set_source_rgba(cr, 0, 0, 0, 1);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_flush(mask);

    std::vector<float> a(n * n), tmp(n * n);
    const int mstride = cairo_image_surface_get_stride(mask);
    const uint8_t *mdata = cairo_image_surface_get_data(mask);
    for (int y = 0; y < n; y++)
    {
        for (int x = 0; x < n; x++)
        {
            a[y * n + x] = mdata[y * mstride + x] / 255.0f;
        }
    }

    cairo_surface_destroy(mask);

    if (sigma > 0.3)
    {
        for (int bsz : boxes_for_gauss(sigma, 3))
        {
            int r = (bsz - 1) / 2;
            box_blur_h(a, tmp, n, n, r);
            box_blur_v(tmp, a, n, n, r);
        }
    }

    img->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
    cairo_surface_flush(img->surface);
    uint8_t *data = cairo_image_surface_get_data(img->surface);
    const int stride = cairo_image_surface_get_stride(img->surface);
    for (int y = 0; y < n; y++)
    {
        auto row = (uint32_t*)(data + y * stride);
        for (int x = 0; x < n; x++)
        {
            /* Premultiplied black: only the alpha channel is set. */
            int alpha = (int)std::lround(std::clamp(a[y * n + x] * p.alpha, 0.0, 1.0) * 255);
            row[x] = (uint32_t)alpha << 24;
        }
    }

    cairo_surface_mark_dirty(img->surface);

    /* Nothing below the frame: translucent windows must not show the shadow. */
    cr = cairo_create(img->surface);
    rounded_rect(cr, E, E, fc, fc, radius_px);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_flush(img->surface);
    return img;
}
}
