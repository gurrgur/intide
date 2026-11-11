// The stretched shadow mask matches blurring the full-size panel shape.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <utility>

#include "shadow.hpp"

static cairo_surface_t *reference(int pw, int ph, float scale, double s, double w, double h, double radius)
{
    auto mask = cairo_image_surface_create(CAIRO_FORMAT_A8, pw, ph);
    auto cr   = cairo_create(mask);
    cairo_scale(cr, scale, scale);
    alttab::rounded_rect(cr, s, s + s * 0.25, w, h, radius);
    cairo_set_source_rgba(cr, 0, 0, 0, 1);
    cairo_fill(cr);
    cairo_destroy(cr);
    alttab::blur_alpha(mask, std::max(1, (int)std::round(s * scale / 3)), 3);
    return mask;
}

int main()
{
    int failures = 0;
    for (float scale : {1.0f, 1.25f, 1.5f, 2.0f})
    {
        for (auto [w, h] : {std::pair{40.0, 30.0}, std::pair{300.0, 120.0}, std::pair{1200.0, 480.0},
            std::pair{1707.0, 913.0}})
        {
            const double s = 24, radius = 16;
            const int pw = (int)std::ceil((w + 2 * s) * scale);
            const int ph = (int)std::ceil((h + 2 * s) * scale);
            auto fast = alttab::shadow_mask(pw, ph, scale, s, w, h, radius);
            auto full = reference(pw, ph, scale, s, w, h, radius);
            cairo_surface_flush(fast);
            cairo_surface_flush(full);
            assert(cairo_image_surface_get_width(fast) == pw && cairo_image_surface_get_height(fast) == ph);
            const unsigned char *a = cairo_image_surface_get_data(fast);
            const unsigned char *b = cairo_image_surface_get_data(full);
            const int sa = cairo_image_surface_get_stride(fast);
            const int sb = cairo_image_surface_get_stride(full);
            int worst = 0;
            for (int y = 0; y < ph; y++)
            {
                for (int x = 0; x < pw; x++)
                {
                    worst = std::max(worst, std::abs(a[y * sa + x] - b[y * sb + x]));
                }
            }

            if (worst > 1)
            {
                std::printf("FAIL scale %.2f panel %gx%g: max difference %d\n", scale, w, h, worst);
                failures++;
            }

            cairo_surface_destroy(fast);
            cairo_surface_destroy(full);
        }
    }

    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
