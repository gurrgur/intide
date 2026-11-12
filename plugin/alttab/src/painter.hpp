#pragma once

#include <memory>
#include <string>

#include <wayfire/geometry.hpp>
#include <wayfire/render.hpp>
#include <wayfire/config/types.hpp>

#include "icons.hpp"

namespace alttab
{
/** A texture together with the logical rectangle it was painted for. */
struct painted_t
{
    std::shared_ptr<wf::texture_t> tex;
    /* Logical size of the texture. */
    double width = 0, height = 0;
    /* If > 0: a small version of a larger image, drawn as nine slices. The outer @slice
     * logical pixels on each side are its edges and corners; the middle is uniform and
     * stretched (see draw_sliced in panel-node.cpp). */
    double slice = 0;
};

struct theme_t
{
    wf::color_t panel{0.12, 0.12, 0.14, 0.92};
    wf::color_t border{1, 1, 1, 0.08};
    wf::color_t text{1, 1, 1, 0.95};
    wf::color_t selection_fill{1, 1, 1, 0.10};
    wf::color_t selection_border{0.38, 0.62, 1.0, 1.0};
    double selection_width = 2;
    double panel_radius = 16;
    double tile_radius  = 10;
    double shadow = 24; /* shadow blur radius around the panel */
    std::string font = "Sans 10";
    std::string icon_theme;
};

/** Panel background with drop shadow, for the panel grown by theme.shadow on each side. Large panels
 * come back as a small sliced image (painted_t::slice), so painting does not grow with the panel. */
painted_t paint_panel(double w, double h, float scale, const theme_t& theme);

/** Rounded selection highlight of the given size (the outer edge of the border). */
painted_t paint_selection(double w, double h, float scale, const theme_t& theme);

/** Icon + ellipsized title, vertically centered in w x h. @reserve_right keeps room for a close button. */
painted_t paint_header(double w, double h, float scale, const theme_t& theme,
    const std::shared_ptr<app_icon_t>& icon, const std::string& app_id, const std::string& title,
    double reserve_right);

/** An app icon (or a letter badge when there is none) of the given size. */
painted_t paint_icon(double size, float scale, const std::shared_ptr<app_icon_t>& icon,
    const std::string& app_id);

/** Title centered in w x h, ellipsized in the middle. */
painted_t paint_label(double w, double h, float scale, const theme_t& theme, const std::string& title);

/** Round close button. @hover draws it highlighted (red). */
painted_t paint_close_button(double size, float scale, bool hover);
}
