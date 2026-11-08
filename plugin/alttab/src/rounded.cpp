#include "rounded.hpp"

#include <algorithm>
#include <cmath>

#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/scene-render.hpp>

namespace alttab
{
namespace
{
constexpr int COVERAGE_LEVELS = 8;
}

wf::buffer_allocation_hints_t buffer_hints(wf::output_t *output, bool alpha)
{
    return wf::buffer_allocation_hints_t{.needs_alpha = alpha, .hdr_linear = output->is_hdr()};
}

void rounded_mask_t::update(wf::dimensions_t new_size, double new_radius, float new_scale)
{
    if ((new_size == size) && (std::abs(new_radius - radius) < 0.01) && (new_scale == scale))
    {
        return;
    }

    size   = new_size;
    radius = new_radius;
    scale  = new_scale;
    levels.clear();

    const double w  = size.width, h = size.height;
    const double px = 1.0 / scale;
    const double r_px = std::clamp(radius, 0.0, std::min(w, h) / 2) * scale;
    const int n = (int)std::ceil(r_px);
    const double k = n * px; // corner box size, logical

    std::vector<wf::regionf_t> regions(COVERAGE_LEVELS + 1);
    auto& full = regions[COVERAGE_LEVELS];
    full |= wf::geometry_t{k, 0, std::max(0.0, w - 2 * k), h};
    full |= wf::geometry_t{0, k, k, std::max(0.0, h - 2 * k)};
    full |= wf::geometry_t{w - k, k, k, std::max(0.0, h - 2 * k)};

    for (int j = 0; j < n; j++)
    {
        for (int i = 0; i < n; i++)
        {
            // Coverage of pixel (i, j) of the top-left corner box by a circle centered at (r, r).
            const double dx = r_px - (i + 0.5), dy = r_px - (j + 0.5);
            double cover = 1.0;
            if ((dx > 0) && (dy > 0))
            {
                cover = std::clamp(r_px - std::hypot(dx, dy) + 0.5, 0.0, 1.0);
            }

            const int level = (int)std::round(cover * COVERAGE_LEVELS);
            if (level == 0)
            {
                continue;
            }

            const double x = i * px, y = j * px;
            auto& reg = regions[level];
            reg |= wf::geometry_t{x, y, px, px};
            reg |= wf::geometry_t{w - x - px, y, px, px};
            reg |= wf::geometry_t{x, h - y - px, px, px};
            reg |= wf::geometry_t{w - x - px, h - y - px, px, px};
        }
    }

    for (int l = 1; l <= COVERAGE_LEVELS; l++)
    {
        if (!regions[l].empty())
        {
            levels.push_back({(float)l / COVERAGE_LEVELS, std::move(regions[l])});
        }
    }
}

void copy_rounded(wf::auxilliary_buffer_t& dst, const std::shared_ptr<wf::texture_t>& src,
    wf::dimensions_t size, float scale, const rounded_mask_t& mask, wf::output_t *output)
{
    dst.allocate({(int)std::ceil(size.width * scale), (int)std::ceil(size.height * scale)}, 1.0,
        buffer_hints(output));

    wf::render_target_t target{dst};
    target.geometry = {0, 0, (double)size.width, (double)size.height};
    target.scale    = scale;

    // No instances: the pass only clears, then the masked copies are added to it.
    std::vector<wf::scene::render_instance_uptr> none;
    wf::render_pass_params_t params;
    params.instances = &none;
    params.target    = target;
    params.damage    = target.geometry;
    params.background_color = {0, 0, 0, 0};
    params.flags = wf::RPASS_CLEAR_BACKGROUND;
    wf::render_pass_t pass{params};
    pass.run_partial();
    for (auto& [alpha, region] : mask.levels)
    {
        pass.add_texture(src, target, target.geometry, region, alpha);
    }

    pass.submit();
}

void blur_by_halving(std::vector<wf::auxilliary_buffer_t>& levels, wf::dimensions_t size,
    wf::output_t *output)
{
    std::vector<wf::geometry_t> boxes{{0, 0, (double)size.width, (double)size.height}};
    for (size_t i = 1; i < levels.size(); i++)
    {
        auto& prev = boxes.back();
        wf::geometry_t box{0, 0, std::max(1.0, std::ceil(prev.width / 2)), std::max(1.0, std::ceil(prev.height / 2))};
        levels[i].allocate({(int)box.width, (int)box.height}, 1.0, buffer_hints(output, false));
        levels[i].get_renderbuffer().blit(levels[i - 1], prev, box);
        boxes.push_back(box);
    }

    for (size_t i = levels.size() - 1; i > 0; i--)
    {
        levels[i - 1].get_renderbuffer().blit(levels[i], boxes[i], boxes[i - 1]);
    }
}
}
