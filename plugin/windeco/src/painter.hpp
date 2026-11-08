#pragma once

#include <cairo.h>
#include <memory>
#include <string>
#include <vector>
#include "style.hpp"
#include "icons.hpp"

namespace windeco
{
/** Integer box in physical pixels. */
struct ibox_t
{
    int x = 0, y = 0, w = 0, h = 0;

    int right() const
    {
        return x + w;
    }

    int bottom() const
    {
        return y + h;
    }

    bool empty() const
    {
        return w <= 0 || h <= 0;
    }

    bool contains(double px, double py) const
    {
        return px >= x && px < x + w && py >= y && py < y + h;
    }

    ibox_t translated(int dx, int dy) const
    {
        return {x + dx, y + dy, w, h};
    }

    bool operator ==(const ibox_t& o) const
    {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }

    bool operator !=(const ibox_t& o) const
    {
        return !(*this == o);
    }
};

enum button_kind_t
{
    BUTTON_MINIMIZE,
    BUTTON_MAXIMIZE,
    BUTTON_RESTORE,
    BUTTON_CLOSE,
};

struct frame_state_t
{
    bool maximized  = false; // all edges tiled
    bool tiled      = false; // any edge tiled
    bool has_minimize = true;
    bool has_maximize = true;
    bool maximize_enabled = true;
    bool outline = false; // outline only: no title bar, for client-side decorated windows

    bool operator ==(const frame_state_t& o) const
    {
        return maximized == o.maximized && tiled == o.tiled && has_minimize == o.has_minimize &&
               has_maximize == o.has_maximize && maximize_enabled == o.maximize_enabled &&
               outline == o.outline;
    }
};

/**
 * Layout of the decoration in physical pixels, relative to the top-left pixel
 * of the client surface. Everything is integer so that it can be placed 1:1 on
 * the framebuffer pixel grid.
 */
struct px_layout_t
{
    double scale = 1;
    int cw = 0, ch = 0; // client size
    int bl = 0, br = 0, bt = 0, bb = 0; // border widths
    int caption = 0; // caption height (below the top border)
    int radius  = 0; // outer corner radius, 0 for square corners
    bool outline = false; // no title bar: the top corners are rounded and clipped too
    ibox_t frame; // everything we draw (without shadow)
    ibox_t titlebar; // top part of the frame, above the client

    struct button_t
    {
        button_kind_t kind;
        ibox_t box;
        bool enabled = true;
    };

    std::vector<button_t> buttons;
    ibox_t icon; // empty if no icon
    ibox_t text;
};

/**
 * @param caption_px If positive, the caption height in pixels (used to fill the
 *   exact space between the top of the view geometry and the client).
 */
px_layout_t compute_layout(const style_t& style, double scale, int cw, int ch, const frame_state_t& state,
    int caption_px = -1);

/** Logical margins matching compute_layout() at the given scale. */
struct margins_t
{
    double left, right, top, bottom;
};
margins_t compute_margins(const style_t& style, double scale, const frame_state_t& state);

/* All painters return ARGB32 surfaces in physical pixels, owned by the caller. */

cairo_surface_t *paint_titlebar(const style_t& style, const px_layout_t& layout, bool active,
    const std::string& title, const std::shared_ptr<app_icon_t>& icon);

cairo_surface_t *paint_button(const style_t& style, const px_layout_t& layout, size_t index,
    bool active, double hover, bool pressed);

/**
 * One rounded corner of the outline (radius x radius pixels). Bottom corners
 * always, top corners only in outline mode (otherwise the title bar has them).
 */
cairo_surface_t *paint_corner(const style_t& style, const px_layout_t& layout, bool right, bool top,
    bool active);

/** A client pixel which is not fully inside the rounded frame. */
struct corner_pixel_t
{
    int x, y; // relative to the client
    float coverage; // part of the pixel inside the frame, in [0, 1)
};

/** All client pixels in the rounded corners (bottom, and top in outline mode) which are not fully inside
 * the frame. */
std::vector<corner_pixel_t> client_corner_pixels(const px_layout_t& layout);

/** A rounded corner square of the frame, relative to the client. */
ibox_t corner_box(const px_layout_t& layout, bool right, bool top);

struct shadow_image_t
{
    cairo_surface_t *surface = nullptr;
    int extent = 0; // how far the shadow reaches beyond the frame
    int core   = 0; // corner tile size inside the frame
    ~shadow_image_t();
};

/**
 * A 9-slice shadow image: the frame is a (2*core + 1)^2 square at (extent, extent),
 * the shadow is cut out below the frame shape.
 */
std::unique_ptr<shadow_image_t> build_shadow(const shadow_params_t& params, double scale, int radius_px);
}
