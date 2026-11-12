#pragma once

#include <functional>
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
 * Results (including misses) are cached. Slow on a miss (reads desktop entries, icon
 * themes and SVGs): call it from a background thread (wfde::background_jobs_t).
 */
std::shared_ptr<app_icon_t> lookup_app_icon(const std::string& app_id, const std::string& theme);

/** The cached result for the app id, without loading; @known is false if it was never looked up. */
std::shared_ptr<app_icon_t> cached_app_icon(const std::string& app_id, const std::string& theme, bool& known);

/** Drop all cached icons and indices. */
void clear_icon_cache();

/** The background thread for icon lookups, from plugin init to fini. */
void icon_jobs_start();
void icon_jobs_stop();

/** Look the icon up in the background, then call @done on the main thread (once cached). */
void request_app_icon(const std::string& app_id, const std::string& theme, std::function<void()> done);
}
