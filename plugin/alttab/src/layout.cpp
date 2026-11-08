#include "layout.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace alttab
{
namespace
{
/* Thumbnails narrower or wider than this (relative to their height) are
 * letterboxed, so a tall terminal or an ultra-wide window can't break the row. */
constexpr double MIN_ASPECT = 0.6;
constexpr double MAX_ASPECT = 2.0;

struct row_t
{
    std::vector<int> items;
    double width = 0;
};

double content_width(const layout_params_t& p, double aspect, double size)
{
    if (p.style == style_t::ICONS)
    {
        return size;
    }

    return std::round(std::clamp(aspect, MIN_ASPECT, MAX_ASPECT) * size);
}

double tile_height(const layout_params_t& p, double size)
{
    double h = size + 2 * p.tile_padding;
    if (p.style == style_t::THUMBNAILS)
    {
        h += p.header_height;
    }

    return h;
}

std::vector<row_t> flow(const layout_params_t& p, const std::vector<double>& aspects, double size,
    double max_row)
{
    std::vector<row_t> rows;
    for (int i = 0; i < (int)aspects.size(); i++)
    {
        double w = content_width(p, aspects[i], size) + 2 * p.tile_padding;
        if (rows.empty() || (!rows.back().items.empty() && (rows.back().width + p.tile_gap + w > max_row)))
        {
            rows.push_back({});
        }

        auto& row = rows.back();
        row.width += (row.items.empty() ? 0 : p.tile_gap) + w;
        row.items.push_back(i);
    }

    return rows;
}

double rows_height(const layout_params_t& p, int rows, double size)
{
    double h = rows * tile_height(p, size) + std::max(0, rows - 1) * p.tile_gap;
    if (p.style == style_t::ICONS)
    {
        h += p.label_height;
    }

    return h;
}
}

layout_result_t compute_layout(const layout_params_t& p, const std::vector<double>& aspects)
{
    layout_result_t result;
    if (aspects.empty())
    {
        return result;
    }

    const double max_row = std::max(1.0, p.area.width * p.max_width - 2 * p.panel_padding);
    const double max_h   = std::max(1.0, p.area.height * p.max_height - 2 * p.panel_padding);

    // Prefer few rows with big content: shrink step by step until it fits.
    double size = std::max(p.content_size, p.min_content_size);
    std::vector<row_t> rows;
    while (true)
    {
        rows = flow(p, aspects, size, max_row);
        if ((rows_height(p, rows.size(), size) <= max_h) || (size <= p.min_content_size))
        {
            break;
        }

        size = std::max(p.min_content_size, std::floor(size * 0.9));
    }

    double inner_w = 0;
    for (auto& r : rows)
    {
        inner_w = std::max(inner_w, r.width);
    }

    if (p.style == style_t::ICONS)
    {
        // Leave room for a reasonable title even with a single icon.
        inner_w = std::max(inner_w, std::min(max_row, 320.0));
    }

    const double inner_h = rows_height(p, rows.size(), size);
    result.panel.width  = std::round(inner_w + 2 * p.panel_padding);
    result.panel.height = std::round(inner_h + 2 * p.panel_padding);
    result.panel.x = std::round(p.area.x + (p.area.width - result.panel.width) / 2);
    result.panel.y = std::round(p.area.y + (p.area.height - result.panel.height) / 2);
    result.content_size = size;
    result.rows = rows.size();
    result.tiles.resize(aspects.size());

    const double th = tile_height(p, size);
    double y = result.panel.y + p.panel_padding;
    for (int r = 0; r < (int)rows.size(); r++)
    {
        double x = result.panel.x + std::round((result.panel.width - rows[r].width) / 2);
        for (int i : rows[r].items)
        {
            const double cw = content_width(p, aspects[i], size);
            auto& t = result.tiles[i];
            t.row  = r;
            t.tile = {x, y, cw + 2 * p.tile_padding, th};
            double cy = y + p.tile_padding;
            if (p.style == style_t::THUMBNAILS)
            {
                t.header = {x + p.tile_padding, cy, cw, p.header_height};
                cy += p.header_height;
            } else
            {
                t.header = {x, y, 0, 0};
            }

            t.content = {x + p.tile_padding, cy, cw, size};

            // Fit the real aspect ratio into the content box.
            double a  = (aspects[i] > 0) ? aspects[i] : 1.0;
            double pw = cw, ph = size;
            if (pw / ph > a)
            {
                pw = std::round(ph * a);
            } else
            {
                ph = std::round(pw / a);
            }

            t.preview = {
                t.content.x + std::round((cw - pw) / 2),
                t.content.y + std::round((size - ph) / 2),
                pw, ph,
            };
            x += t.tile.width + p.tile_gap;
        }

        y += th + p.tile_gap;
    }

    if (p.style == style_t::ICONS)
    {
        result.label = {
            result.panel.x + p.panel_padding,
            result.panel.y + result.panel.height - p.panel_padding - p.label_height,
            result.panel.width - 2 * p.panel_padding,
            p.label_height,
        };
    }

    return result;
}

int vertical_neighbour(const layout_result_t& layout, int index, int dir)
{
    if ((index < 0) || (index >= (int)layout.tiles.size()))
    {
        return index;
    }

    const auto& from = layout.tiles[index];
    const int row    = from.row + dir;
    const double cx  = from.tile.x + from.tile.width / 2;
    int best = index;
    double best_d = std::numeric_limits<double>::max();
    for (int i = 0; i < (int)layout.tiles.size(); i++)
    {
        const auto& t = layout.tiles[i];
        if (t.row != row)
        {
            continue;
        }

        double d = std::abs(t.tile.x + t.tile.width / 2 - cx);
        if (d < best_d)
        {
            best_d = d;
            best   = i;
        }
    }

    return best;
}

int tile_at(const layout_result_t& layout, wf::pointf_t p)
{
    for (int i = 0; i < (int)layout.tiles.size(); i++)
    {
        const auto& t = layout.tiles[i].tile;
        if ((p.x >= t.x) && (p.x < t.x + t.width) && (p.y >= t.y) && (p.y < t.y + t.height))
        {
            return i;
        }
    }

    return -1;
}
}
