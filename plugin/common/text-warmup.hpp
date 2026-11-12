#pragma once

/*
 * The first text a process draws with Pango loads the fontconfig configuration and the
 * fonts (~30ms). Plugins call warm_up_text() from init(), while the session starts, so
 * that this does not stall the first frame that shows text (e.g. the first title bar).
 */

#include <string>

#include <cairo.h>
#include <pango/pangocairo.h>

namespace wfde
{
inline void warm_up_text(const std::string& font)
{
    auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 32);
    auto cr = cairo_create(surface);
    auto layout = pango_cairo_create_layout(cr);
    auto desc   = pango_font_description_from_string(font.empty() ? "Sans 10" : font.c_str());
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, "Untitled - Window Ag 0123", -1);
    int width, height;
    pango_layout_get_pixel_size(layout, &width, &height);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(desc);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
}
}
