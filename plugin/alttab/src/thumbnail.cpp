#include "thumbnail.hpp"
#include "rounded.hpp"

#include <algorithm>
#include <cmath>

#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/region.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/view.hpp>

namespace alttab
{
thumbnail_t::thumbnail_t(wayfire_toplevel_view view, wf::output_t *output) : view(view), output(output)
{}

wf::geometry_t thumbnail_t::source_box() const
{
    auto bbox = view->get_surface_root_node()->get_bounding_box();
    auto geom = view->get_geometry();
    auto box  = wf::geometry_intersection(bbox, geom);
    // Client-side shadows are outside the window geometry; leave them out.
    return ((box.width >= 1) && (box.height >= 1)) ? box : bbox;
}

bool thumbnail_t::needs_update(wf::dimensions_t size, double radius) const
{
    return dirty || !have_final || (size != last_size) || (std::abs(radius - last_radius) > 0.01) ||
           (output->handle->scale != last_scale);
}

std::shared_ptr<wf::texture_t> thumbnail_t::current() const
{
    if (!have_final)
    {
        return nullptr;
    }

    auto tex = wf::texture_t::from_aux(const_cast<wf::auxilliary_buffer_t&>(final));
    tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
    return tex;
}

std::shared_ptr<wf::texture_t> thumbnail_t::update(std::vector<wf::scene::render_instance_uptr>& instances,
    wf::dimensions_t size, double radius)
{
    const float scale = output->handle->scale;
    if ((size.width <= 0) || (size.height <= 0))
    {
        return nullptr;
    }

    const bool shape_changed = (size != last_size) || (std::abs(radius - last_radius) > 0.01) ||
        (scale != last_scale);
    if (!dirty && !shape_changed && have_final)
    {
        auto tex = wf::texture_t::from_aux(final);
        tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
        return tex;
    }

    auto src = source_box();
    if ((src.width < 1) || (src.height < 1))
    {
        return nullptr;
    }

    // 1. The window at full resolution.
    wf::dimensions_t full_px{(int)std::ceil(src.width * scale), (int)std::ceil(src.height * scale)};
    full.allocate(full_px, 1.0, buffer_hints(output));
    {
        wf::render_target_t target{full};
        target.geometry = src;
        target.scale    = scale;

        wf::render_pass_params_t params;
        params.instances = &instances;
        params.damage    = src;
        params.target    = target;
        params.reference_output = output;
        params.background_color = {0, 0, 0, 0};
        params.flags = wf::RPASS_CLEAR_BACKGROUND;
        wf::render_pass_t::run(params);
    }

    // 2. Halve until at most twice the final size.
    const wf::dimensions_t final_px{(int)std::ceil(size.width * scale), (int)std::ceil(size.height * scale)};
    wf::auxilliary_buffer_t *source = &full;
    wf::dimensions_t source_px = full_px;
    size_t used = 0;
    while ((source_px.width / 2 >= 2 * final_px.width) && (source_px.height / 2 >= 2 * final_px.height))
    {
        if (levels.size() <= used)
        {
            levels.emplace_back();
        }

        wf::dimensions_t half{std::max(1, (source_px.width + 1) / 2), std::max(1, (source_px.height + 1) / 2)};
        levels[used].allocate(half, 1.0, buffer_hints(output));
        levels[used].get_renderbuffer().blit(*source,
            {0, 0, (double)source_px.width, (double)source_px.height},
            {0, 0, (double)half.width, (double)half.height});
        source    = &levels[used];
        source_px = half;
        used++;
    }

    levels.resize(used);

    // 3. Final size with rounded corners.
    mask.update(size, radius, scale);
    auto src_tex = wf::texture_t::from_aux(*source);
    src_tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
    // The buffer may be bigger than what was rendered into it.
    src_tex->set_source_box(wlr_fbox{0, 0, (double)source_px.width, (double)source_px.height});
    copy_rounded(final, src_tex, size, scale, mask, output);

    have_final  = true;
    dirty       = false;
    last_size   = size;
    last_radius = radius;
    last_scale  = scale;

    auto tex = wf::texture_t::from_aux(final);
    tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
    return tex;
}
}
