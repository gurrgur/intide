#pragma once

#include <vector>
#include <wayfire/geometry.hpp>

namespace alttab
{
enum class style_t
{
    /* Live window previews with an icon + title header (Windows 11 style). */
    THUMBNAILS,
    /* Big app icons; the selected window's title below them (GNOME style). */
    ICONS,
};

struct layout_params_t
{
    style_t style = style_t::THUMBNAILS;
    /* Area the panel must fit in, output-local logical pixels. */
    wf::geometry_t area{0, 0, 1920, 1080};
    /* Fraction of the area width/height the panel may use. */
    double max_width  = 0.9;
    double max_height = 0.8;

    /* Wanted thumbnail height (thumbnails) or icon size (icons). */
    double content_size = 160;
    /* Smallest thumbnail height / icon size before rows overflow. */
    double min_content_size = 48;

    double panel_padding = 16; /* panel edge to tiles */
    double tile_gap = 8;       /* between tiles */
    double tile_padding = 8;   /* tile edge to its content */
    double header_height = 28; /* icon + title row above a thumbnail */
    double label_height  = 36; /* title strip below the icons (icons style) */
};

struct tile_layout_t
{
    wf::geometry_t tile;    /* whole tile (selection frame goes around it) */
    wf::geometry_t header;  /* icon + title row (thumbnails), empty for icons */
    wf::geometry_t content; /* box for the thumbnail / icon */
    wf::geometry_t preview; /* thumbnail fitted into content, keeping aspect */
    int row = 0;
};

struct layout_result_t
{
    wf::geometry_t panel{0, 0, 0, 0};
    std::vector<tile_layout_t> tiles;
    /* Title strip (icons style only). */
    wf::geometry_t label{0, 0, 0, 0};
    double content_size = 0;
    int rows = 0;
};

/**
 * Lay out tiles for windows with the given aspect ratios (width / height),
 * in order, in centered rows. Shrinks the content size until everything fits.
 */
layout_result_t compute_layout(const layout_params_t& params, const std::vector<double>& aspects);

/** Index of the tile in the row above (@dir = -1) or below (+1) that is closest horizontally. */
int vertical_neighbour(const layout_result_t& layout, int index, int dir);

/** Index of the tile at @p (output-local), or -1. */
int tile_at(const layout_result_t& layout, wf::pointf_t p);
}
