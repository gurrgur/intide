#pragma once

#include <memory>
#include <string>
#include <cairo.h>

namespace windeco
{
/** An application icon. Vector icons are kept as vectors so that they can be
 * rasterized at the exact physical pixel size. */
class app_icon_t
{
  public:
    virtual ~app_icon_t() = default;
    /** Draw the icon into the square (x, y, size, size) of @cr (device pixels). */
    virtual void draw(cairo_t *cr, double x, double y, double size) const = 0;
};

/**
 * Find the icon for the given app id. Returns nullptr if none was found.
 * Results (including misses) are cached.
 */
std::shared_ptr<app_icon_t> lookup_app_icon(const std::string& app_id, const std::string& theme);

/** Drop all cached icons and indices. */
void clear_icon_cache();
}
