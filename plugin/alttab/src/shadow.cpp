#include "shadow.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace alttab
{
void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    r = std::clamp(r, 0.0, std::min(w, h) / 2);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

/** Horizontal + vertical box blur of an A8 surface, @passes times (approximates a gaussian).
 * Direct pointer loops: the panel shadow covers millions of pixels at 4K, so no per-pixel
 * indirection (a std::function accessor here made opening Alt+Tab stall for ~60ms). */
void blur_alpha(cairo_surface_t *s, int radius, int passes)
{
    if (radius <= 0)
    {
        return;
    }

    cairo_surface_flush(s);
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    const int stride = cairo_image_surface_get_stride(s);
    unsigned char *data = cairo_image_surface_get_data(s);
    std::vector<int> line(std::max(w, h));
    const int div = 2 * radius + 1;

    // One line of @len samples starting at @first, @step bytes apart; edges are clamped.
    const auto blur_line = [&] (unsigned char *first, int len, int step)
    {
        for (int i = 0; i < len; i++)
        {
            line[i] = first[i * step];
        }

        int sum = 0;
        for (int i = -radius; i <= radius; i++)
        {
            sum += line[std::clamp(i, 0, len - 1)];
        }

        for (int i = 0; i < len; i++)
        {
            first[i * step] = (unsigned char)(sum / div);
            sum += line[std::min(i + radius + 1, len - 1)] - line[std::max(i - radius, 0)];
        }
    };

    for (int p = 0; p < passes; p++)
    {
        for (int y = 0; y < h; y++)
        {
            blur_line(data + y * stride, w, 1);
        }

        for (int x = 0; x < w; x++)
        {
            blur_line(data + x, h, stride);
        }
    }

    cairo_surface_mark_dirty(s);
}

/**
 * The panel's shadow mask (pw x ph device pixels): the rounded panel shape, @s below its
 * top-left by (s, 1.25 s), box-blurred. Along a straight edge every row (or column) of the
 * blur is the same, so only a small panel with the same corners is blurred and its middle
 * row and column are repeated: same pixels as blurring the full size, at a fraction of the
 * cost (blurring a 4K panel stalled Alt+Tab's opening by ~30ms).
 */
cairo_surface_t *shadow_mask(int pw, int ph, float scale, double s, double w, double h, double radius)
{
    const int blur  = std::max(1, (int)std::round(s * scale / 3));
    const int reach = 3 * blur + (int)std::ceil(std::min(radius, std::min(w, h) / 2) * scale) + 2;
    // Device pixels from each side of the canvas that differ from the straight middle.
    const int left = (int)std::ceil(s * scale) + reach, right = left;
    const int top  = (int)std::ceil(1.25 * s * scale) + reach;
    const int bottom = std::max(0, ph - (int)std::floor((1.25 * s + h) * scale)) + reach;
    const int sw = std::min(pw, left + right + 1), sh = std::min(ph, top + bottom + 1);

    // The small panel: the full one with its straight edges shortened.
    auto small = cairo_image_surface_create(CAIRO_FORMAT_A8, sw, sh);
    auto mcr   = cairo_create(small);
    cairo_scale(mcr, scale, scale);
    rounded_rect(mcr, s, s + s * 0.25, w - (pw - sw) / scale, h - (ph - sh) / scale, radius);
    cairo_set_source_rgba(mcr, 0, 0, 0, 1);
    cairo_fill(mcr);
    cairo_destroy(mcr);
    blur_alpha(small, blur, 3);
    if ((sw == pw) && (sh == ph))
    {
        return small;
    }

    auto mask = cairo_image_surface_create(CAIRO_FORMAT_A8, pw, ph);
    cairo_surface_flush(small);
    cairo_surface_flush(mask);
    const unsigned char *src = cairo_image_surface_get_data(small);
    unsigned char *dst = cairo_image_surface_get_data(mask);
    const int sstride = cairo_image_surface_get_stride(small), dstride = cairo_image_surface_get_stride(mask);
    const auto from = [] (int i, int full, int part, int head)
    {
        return (i < head) ? i : (i >= full - (part - head - 1)) ? i - (full - part) : head;
    };
    for (int y = 0; y < ph; y++)
    {
        const unsigned char *row = src + from(y, ph, sh, top) * sstride;
        unsigned char *out = dst + y * dstride;
        for (int x = 0; x < pw; x++)
        {
            out[x] = row[from(x, pw, sw, left)];
        }
    }

    cairo_surface_mark_dirty(mask);
    cairo_surface_destroy(small);
    return mask;
}
}
