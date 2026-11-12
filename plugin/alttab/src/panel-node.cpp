#include "panel-node.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/region.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/view.hpp>
#include <wayfire/core.hpp>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/util.hpp>

namespace alttab
{
namespace
{
constexpr std::chrono::milliseconds THUMBNAIL_BUDGET{3};

class panel_instance_t : public wf::scene::render_instance_t
{
    std::shared_ptr<panel_node_t> self;
    wf::wl_idle_call more_thumbnails;
    wf::scene::damage_callback push_damage;
    /* Render instances of each shown window, for its thumbnail. */
    std::map<wayfire_toplevel_view, std::vector<wf::scene::render_instance_uptr>> views;
    /* Thumbnails for the frame being drawn. */
    std::map<wayfire_toplevel_view, std::shared_ptr<wf::texture_t>> textures;
    std::shared_ptr<wf::texture_t> backdrop;

    wf::signal::connection_t<wf::scene::node_damage_signal> on_self_damage =
        [=] (wf::scene::node_damage_signal *ev)
    {
        push_damage(ev->region);
    };

    const tile_t *tile_of(wayfire_toplevel_view view)
    {
        for (auto& t : self->state.tiles)
        {
            if (t.view == view)
            {
                return &t;
            }
        }

        return nullptr;
    }

  public:
    panel_instance_t(panel_node_t *node, wf::scene::damage_callback push_damage) : push_damage(push_damage)
    {
        self = std::dynamic_pointer_cast<panel_node_t>(node->shared_from_this());
        self->connect(&on_self_damage);
        if (!self->state.thumbnails)
        {
            return;
        }

        for (auto& t : self->state.tiles)
        {
            auto view = t.view;
            if (!self->thumbs.count(view))
            {
                self->thumbs[view] = std::make_unique<thumbnail_t>(view, self->output);
            }

            auto on_damage = [this, view] (const wf::regionf_t&)
            {
                auto it = self->thumbs.find(view);
                if (it != self->thumbs.end())
                {
                    it->second->damage();
                }

                if (auto tile = tile_of(view))
                {
                    this->push_damage(self->to_screen(tile->preview));
                }
            };
            view->get_surface_root_node()->gen_render_instances(views[view], on_damage, self->output);
        }
    }

    void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
        const wf::render_target_t& target, wf::regionf_t& damage) override
    {
        auto bbox = self->get_bounding_box();
        auto ours = damage & bbox;
        if (ours.empty())
        {
            return;
        }

        // Thumbnails and the backdrop need their own render passes, which must not run inside
        // the output's pass.
        const auto start = std::chrono::steady_clock::now();
        // The backdrop (rendered once per opening) counts against the same budget, so the
        // thumbnails start a frame later instead of adding to that frame.
        bool rendered = (self->state.blur > 0) && self->backdrop_pending();
        backdrop = (self->state.blur > 0) ? self->backdrop() : nullptr;
        textures.clear();
        /* Rendering a thumbnail takes several render passes. Opening with many windows
         * rendered them all in one frame, which held up input; now each frame renders
         * thumbnails for at most THUMBNAIL_BUDGET (at least one), the others keep their
         * last image (or the app icon) until a following frame. */
        bool deferred = false;
        for (auto& t : self->state.tiles)
        {
            auto it  = self->thumbs.find(t.view);
            auto vit = views.find(t.view);
            if ((it == self->thumbs.end()) || (vit == views.end()))
            {
                continue;
            }

            const wf::dimensions_t size{(int)std::round(t.preview.width), (int)std::round(t.preview.height)};
            auto& thumb = *it->second;
            if (thumb.needs_update(size, self->state.thumb_radius) && rendered &&
                (std::chrono::steady_clock::now() - start > THUMBNAIL_BUDGET))
            {
                textures[t.view] = thumb.current();
                deferred = true;
                continue;
            }

            rendered |= thumb.needs_update(size, self->state.thumb_radius);
            textures[t.view] = thumb.update(vit->second, size, self->state.thumb_radius);
        }

        if (deferred)
        {
            more_thumbnails.run_once([node = self] () { node->damage_all(); });
        }

        instructions.push_back(wf::scene::render_instruction_t{
                    .instance = this,
                    .target   = target,
                    .damage   = ours,
                });

        // Only the part under an opaque dim is fully hidden.
        if (self->state.dim * self->state.opacity >= 1.0)
        {
            damage ^= bbox;
        }
    }

    void draw(const wf::scene::render_instruction_t& data, const painted_t& p, wf::geometry_t rect,
        float alpha)
    {
        if (p.tex && (alpha > 0))
        {
            if (p.slice > 0)
            {
                draw_sliced(data, p, rect, alpha);
                return;
            }

            data.pass->add_texture(p.tex, data.target, self->to_screen(rect), data.damage, alpha);
        }
    }

    /** A sliced image (painted_t::slice) stretched over @rect: corners as painted, edges and
     * middle stretched. */
    void draw_sliced(const wf::scene::render_instruction_t& data, const painted_t& p, wf::geometry_t rect,
        float alpha)
    {
        const double tw = p.tex->get_width(), th = p.tex->get_height();
        const double bx = p.slice * tw / p.width, by = p.slice * th / p.height; // band in texels
        const double B  = p.slice;
        const double src_x[3] = {0, bx, tw - bx}, src_w[3] = {bx, tw - 2 * bx, bx};
        const double src_y[3] = {0, by, th - by}, src_h[3] = {by, th - 2 * by, by};
        const double dst_x[3] = {rect.x, rect.x + B, rect.x + rect.width - B};
        const double dst_w[3] = {B, rect.width - 2 * B, B};
        const double dst_y[3] = {rect.y, rect.y + B, rect.y + rect.height - B};
        const double dst_h[3] = {B, rect.height - 2 * B, B};
        for (int j = 0; j < 3; j++)
        {
            for (int i = 0; i < 3; i++)
            {
                if ((dst_w[i] <= 0) || (dst_h[j] <= 0))
                {
                    continue;
                }

                p.tex->set_source_box(wlr_fbox{src_x[i], src_y[j], src_w[i], src_h[j]});
                data.pass->add_texture(p.tex, data.target,
                    self->to_screen({dst_x[i], dst_y[j], dst_w[i], dst_h[j]}), data.damage, alpha);
            }
        }

        p.tex->set_source_box({});
    }

    void render(const wf::scene::render_instruction_t& data) override
    {
        auto& s = self->state;
        const float a = std::clamp(s.opacity, 0.0, 1.0);
        if (a <= 0)
        {
            return;
        }

        if (s.dim > 0)
        {
            data.pass->add_rect({0, 0, 0, s.dim * a}, data.target, self->get_bounding_box(), data.damage);
        }

        if (backdrop)
        {
            data.pass->add_texture(backdrop, data.target, self->to_screen(s.panel), data.damage, a);
        }

        draw(data, s.panel_tex, {s.panel.x - s.shadow, s.panel.y - s.shadow, s.panel.width + 2 * s.shadow,
            s.panel.height + 2 * s.shadow}, a);

        if (s.selection)
        {
            draw(data, s.selection_tex, *s.selection, a);
        }

        for (auto& t : s.tiles)
        {
            const float ta = a * (t.dimmed ? 0.55f : 1.0f);
            if (s.thumbnails)
            {
                draw(data, t.header_tex, t.header, a);
                auto it  = textures.find(t.view);
                auto tex = (it != textures.end()) ? it->second : nullptr;

                if (tex)
                {
                    data.pass->add_texture(tex, data.target, self->to_screen(t.preview), data.damage, ta);
                } else
                {
                    // Nothing rendered (yet): show the icon instead.
                    double sz = std::min({t.content.width, t.content.height, 64.0});
                    draw(data, t.icon_tex, {t.content.x + (t.content.width - sz) / 2,
                        t.content.y + (t.content.height - sz) / 2, sz, sz}, ta);
                }
            } else
            {
                draw(data, t.icon_tex, t.content, ta);
            }
        }

        if (s.close_button)
        {
            draw(data, s.close_tex, *s.close_button, a);
        }

        if (s.label)
        {
            draw(data, s.label_tex, *s.label, a);
        }
    }

    void compute_visibility(wf::output_t *output, wf::regionf_t& visible) override
    {
        // The windows count as visible, so their clients keep drawing frames for the thumbnails.
        for (auto& [view, inst] : views)
        {
            wf::regionf_t region{view->get_surface_root_node()->get_bounding_box()};
            for (auto& ch : inst)
            {
                ch->compute_visibility(output, region);
            }
        }
    }
};
}

panel_node_t::panel_node_t(wf::output_t *output) : node_t(false), output(output)
{}

void panel_node_t::gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
    wf::scene::damage_callback push_damage, wf::output_t *shown_on)
{
    if (shown_on == output)
    {
        instances.push_back(std::make_unique<panel_instance_t>(this, push_damage));
    }
}

wf::geometry_t panel_node_t::get_bounding_box()
{
    return output->get_layout_geometry();
}

std::string panel_node_t::stringify() const
{
    return "alttab-panel";
}

wf::geometry_t panel_node_t::to_screen(wf::geometry_t g) const
{
    auto og = output->get_layout_geometry();
    const double z = state.zoom;
    if (std::abs(z - 1.0) > 1e-4)
    {
        const double cx = state.panel.x + state.panel.width / 2;
        const double cy = state.panel.y + state.panel.height / 2;
        g = {cx + (g.x - cx) * z, cy + (g.y - cy) * z, g.width * z, g.height * z};
    }

    return {g.x + og.x, g.y + og.y, g.width, g.height};
}

std::shared_ptr<wf::texture_t> panel_node_t::backdrop()
{
    if (backdrop_dirty)
    {
        update_backdrop();
        backdrop_dirty = false;
    }

    if (!backdrop_valid)
    {
        return nullptr;
    }

    auto tex = wf::texture_t::from_aux(backdrop_final);
    tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
    return tex;
}

void panel_node_t::update_backdrop()
{
    backdrop_valid = false;
    const auto& p = state.panel;
    if ((p.width < 1) || (p.height < 1))
    {
        return;
    }

    // Render everything below the overlay layer (the panel lives there) around the panel,
    // at half resolution, with some margin so the blur has context at the edges.
    const float scale  = output->handle->scale;
    const int levels   = std::clamp(state.blur, 1, 8);
    const double margin = std::pow(2.0, levels);
    auto og = output->get_layout_geometry();
    wf::geometry_t area{og.x + p.x - margin, og.y + p.y - margin, p.width + 2 * margin, p.height + 2 * margin};
    const float half = scale / 2;
    wf::dimensions_t px{std::max(1, (int)std::ceil(area.width * half)), std::max(1, (int)std::ceil(area.height * half))};

    backdrop_levels.resize(levels + 1);
    backdrop_levels[0].allocate(px, 1.0, buffer_hints(output, false));

    std::vector<wf::scene::render_instance_uptr> instances;
    auto& root = wf::get_core().scene();
    for (auto layer : {wf::scene::layer::TOP, wf::scene::layer::WORKSPACE, wf::scene::layer::BOTTOM,
                       wf::scene::layer::BACKGROUND})
    {
        root->layers[(int)layer]->gen_render_instances(instances, [] (auto) {}, output);
    }

    static wf::option_wrapper_t<wf::color_t> background_color{"core/background_color"};
    wf::render_target_t target{backdrop_levels[0]};
    target.geometry = area;
    target.scale    = half;
    wf::render_pass_params_t params;
    params.instances = &instances;
    params.damage    = area;
    params.target    = target;
    params.background_color = background_color;
    params.flags = wf::RPASS_CLEAR_BACKGROUND;
    wf::render_pass_t::run(params);

    blur_by_halving(backdrop_levels, px, output);

    // Cut out the panel, with its rounded corners.
    auto tex = wf::texture_t::from_aux(backdrop_levels[0]);
    tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
    tex->set_source_box(wlr_fbox{margin * half, margin * half, p.width * half, p.height * half});
    wf::dimensions_t size{(int)std::round(p.width), (int)std::round(p.height)};
    backdrop_mask.update(size, state.panel_radius, scale);
    copy_rounded(backdrop_final, tex, size, scale, backdrop_mask, output);
    backdrop_valid = true;
}

void panel_node_t::damage_all()
{
    wf::scene::damage_node(shared_from_this(), get_bounding_box());
}

void panel_node_t::tiles_changed()
{
    // Drop thumbnails of windows no longer shown.
    for (auto it = thumbs.begin(); it != thumbs.end();)
    {
        bool shown = std::any_of(state.tiles.begin(), state.tiles.end(),
            [&] (const tile_t& t) { return t.view == it->first; });
        it = shown ? std::next(it) : thumbs.erase(it);
    }

    wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
    damage_all();
}
}
