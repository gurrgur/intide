/*
 * Stage renderer for the overview.
 *
 * The per-workspace buffering, damage tracking and buffer rescaling are
 * adapted from Wayfire's workspace wall (plugins/common/workspace-wall.cpp)
 * and workspace stream (src/output/workspace-stream.cpp), commit d399023.
 * Wayfire is MIT licensed, Copyright (c) 2018 Iliya Bozhinov.
 */
#include "stage.hpp"

#include <algorithm>
#include <cmath>
#include <map>

#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/core.hpp>
#include <wayfire/region.hpp>
#include <wayfire/render.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/view.hpp>
#include <wayfire/workspace-set.hpp>

namespace overview
{
namespace
{
using ws_key = std::pair<int, int>;

/**
 * Like Wayfire's workspace stream, but renders only some layers of the
 * output: the wallpaper layers (background, bottom), optionally with the
 * windows (workspace layer). Panels are left out.
 */
class layer_stream_node_t : public wf::scene::node_t
{
  public:
    layer_stream_node_t(wf::output_t *output, wf::point_t ws, bool with_windows, bool panels = false) :
        node_t(false), output(output), ws(ws), with_windows(with_windows), panels(panels)
    {}

    wf::output_t *output;
    wf::point_t ws;
    bool with_windows;
    /* Render only the TOP layer (panels), on a transparent background, even while it is disabled. */
    bool panels;

    wf::geometry_t get_bounding_box() override
    {
        return output->get_relative_geometry();
    }

    std::string stringify() const override
    {
        return "overview-stream " + std::to_string(ws.x) + "," + std::to_string(ws.y);
    }

    class instance_t : public wf::scene::render_instance_t
    {
        layer_stream_node_t *self;
        std::vector<wf::scene::render_instance_uptr> instances;
        std::vector<bool> is_desktop_environment;

        wf::pointf_t get_offset()
        {
            auto g   = self->output->get_relative_geometry();
            auto cws = self->output->wset()->get_current_workspace();
            return {(self->ws.x - cws.x) * g.width, (self->ws.y - cws.y) * g.height};
        }

        bool wanted(const std::shared_ptr<wf::scene::output_node_t>& node)
        {
            using wf::scene::layer;
            if (node == self->output->node_for_layer(layer::BACKGROUND))
            {
                return true;
            }

            if (node == self->output->node_for_layer(layer::BOTTOM))
            {
                return true;
            }

            return self->with_windows && (node == self->output->node_for_layer(layer::WORKSPACE));
        }

      public:
        instance_t(layer_stream_node_t *self, wf::scene::damage_callback push_damage) : self(self)
        {
            auto translate_and_push = [this, push_damage] (wf::regionf_t damage)
            {
                damage += -get_offset();
                damage &= this->self->get_bounding_box();
                if (!damage.empty())
                {
                    push_damage(damage);
                }
            };

            std::vector<std::shared_ptr<wf::scene::output_node_t>> output_nodes;
            if (self->panels)
            {
                output_nodes.push_back(self->output->node_for_layer(wf::scene::layer::TOP));
            } else
            {
                output_nodes = wf::collect_output_nodes(wf::get_core().scene(), self->output);
            }

            for (auto& output_node : output_nodes)
            {
                if (!self->panels && !wanted(output_node))
                {
                    continue;
                }

                for (auto& ch : output_node->get_children())
                {
                    if (!ch->is_enabled())
                    {
                        continue;
                    }

                    auto view = wf::node_to_view(ch);
                    const bool is_de = view && (view->role == wf::VIEW_ROLE_DESKTOP_ENVIRONMENT);
                    size_t before    = instances.size();
                    ch->gen_render_instances(instances, is_de ? push_damage : translate_and_push,
                        self->output);
                    for (size_t i = before; i < instances.size(); i++)
                    {
                        is_desktop_environment.push_back(is_de);
                    }
                }
            }
        }

        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& damage) override
        {
            auto bbox = self->get_bounding_box();
            auto our_damage = damage & bbox;
            if (our_damage.empty())
            {
                return;
            }

            auto offset    = get_offset();
            auto subtarget = target.translated(offset);
            our_damage += offset;
            for (size_t i = 0; i < instances.size(); i++)
            {
                if (is_desktop_environment[i])
                {
                    // Backgrounds etc. are the same on every workspace.
                    our_damage -= offset;
                    instances[i]->schedule_instructions(instructions, target, our_damage);
                    our_damage += offset;
                } else
                {
                    instances[i]->schedule_instructions(instructions, subtarget, our_damage);
                }
            }

            our_damage += -offset;
            damage ^= bbox;
            instructions.push_back(wf::scene::render_instruction_t{
                        .instance = this,
                        .target   = target,
                        .damage   = our_damage,
                    });
        }

        void render(const wf::scene::render_instruction_t& data) override
        {
            static wf::option_wrapper_t<wf::color_t> background_color{"core/background_color"};
            data.pass->clear(data.damage, self->panels ? wf::color_t{0, 0, 0, 0} : (wf::color_t)background_color);
        }

        void compute_visibility(wf::output_t *output, wf::regionf_t& visible) override
        {
            wf::scene::compute_visibility_from_list(instances, output, visible, -get_offset());
        }
    };

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& out,
        wf::scene::damage_callback push_damage, wf::output_t*) override
    {
        out.push_back(std::make_unique<instance_t>(this, push_damage));
    }
};

/** A stream plus the offscreen buffer it is rendered into. */
struct buffered_stream_t
{
    std::shared_ptr<layer_stream_node_t> node;
    wf::auxilliary_buffer_t buffer;
    wf::regionf_t damage;
    float scale = 1.0;
    std::optional<wf::geometry_t> subbox;
};

/* Pixels (in physical units, relative to the top-left corner box) that lie
 * outside a rounded corner, grouped by how much of them is outside. */
struct corner_mask_t
{
    double radius_px = -1;
    /* alpha -> rectangles (x, y, w, h) in physical pixels */
    std::vector<std::pair<double, std::vector<wf::geometry_t>>> levels;

    void compute(double r)
    {
        if (std::abs(r - radius_px) < 0.01)
        {
            return;
        }

        radius_px = r;
        constexpr int N = 4;
        std::vector<std::vector<wf::geometry_t>> runs(N + 1);
        const int n = (int)std::ceil(r);
        for (int j = 0; j < n; j++)
        {
            int run_start   = -1;
            int run_level   = -1;
            const auto flush = [&] (int end)
            {
                if ((run_start >= 0) && (run_level > 0))
                {
                    runs[run_level].push_back({(double)run_start, (double)j, (double)(end - run_start), 1.0});
                }
            };

            for (int i = 0; i <= n; i++)
            {
                int level = 0;
                if (i < n)
                {
                    double dx = r - (i + 0.5), dy = r - (j + 0.5);
                    double outside = std::clamp(std::hypot(dx, dy) - r + 0.5, 0.0, 1.0);
                    if ((dx > 0) && (dy > 0))
                    {
                        level = (int)std::round(outside * N);
                    }
                }

                if (level != run_level)
                {
                    flush(i);
                    run_start = i;
                    run_level = level;
                }
            }
        }

        levels.clear();
        for (int k = 1; k <= N; k++)
        {
            if (!runs[k].empty())
            {
                levels.push_back({(double)k / N, std::move(runs[k])});
            }
        }
    }
};
}

class stage_node_t::impl
{
  public:
    wf::output_t *output;
    /* Drawn on top of the cards, left out of the streams. */
    wf::scene::node_ptr floating;
    std::map<ws_key, buffered_stream_t> streams;
    buffered_stream_t wallpaper;
    buffered_stream_t panels;
    corner_mask_t corners;

    /* Wallpaper blur: buffers at 1/2, 1/4, ... of the wallpaper size. */
    std::vector<wf::auxilliary_buffer_t> blur;
    int blur_levels = 0; /* levels in the current result, -1 = needs update */

    /**
     * Cheap blur: halve the wallpaper @levels times with bilinear filtering
     * (each step averages 2x2 pixels), then scale back up step by step to
     * half size. Only runs when the wallpaper changed.
     */
    void update_blur(int levels)
    {
        auto src_size = wallpaper.buffer.get_size();
        wf::geometry_t src_box = wallpaper.subbox.value_or(
            wf::geometry_t{0, 0, (double)src_size.width, (double)src_size.height});

        blur.resize(levels);
        std::vector<wf::geometry_t> boxes(levels);
        double w = src_box.width, h = src_box.height;
        for (int i = 0; i < levels; i++)
        {
            w = std::max(1.0, std::ceil(w / 2));
            h = std::max(1.0, std::ceil(h / 2));
            boxes[i] = {0, 0, w, h};
            blur[i].allocate({(int)w, (int)h}, 1.0, wf::buffer_allocation_hints_t{.needs_alpha = false});
        }

        // Down
        blur[0].get_renderbuffer().blit(wallpaper.buffer, src_box, boxes[0]);
        for (int i = 1; i < levels; i++)
        {
            blur[i].get_renderbuffer().blit(blur[i - 1], boxes[i - 1], boxes[i]);
        }

        // Up
        for (int i = levels - 1; i > 0; i--)
        {
            blur[i - 1].get_renderbuffer().blit(blur[i], boxes[i], boxes[i - 1]);
        }

        blur_levels = levels;
    }

    impl(wf::output_t *output) : output(output)
    {
        auto grid = output->wset()->get_workspace_grid_size();
        for (int x = 0; x < grid.width; x++)
        {
            for (int y = 0; y < grid.height; y++)
            {
                init_stream(streams[{x, y}], std::make_shared<layer_stream_node_t>(output,
                    wf::point_t{x, y}, true));
            }
        }

        init_stream(wallpaper, std::make_shared<layer_stream_node_t>(output,
            output->wset()->get_current_workspace(), false));
        init_stream(panels, std::make_shared<layer_stream_node_t>(output,
            output->wset()->get_current_workspace(), false, true), true);
    }

    void init_stream(buffered_stream_t& s, std::shared_ptr<layer_stream_node_t> node, bool alpha = false)
    {
        s.node = node;
        auto bbox = node->get_bounding_box();
        s.buffer.allocate(wf::dimensions(bbox), output->handle->scale,
            wf::buffer_allocation_hints_t{.needs_alpha = alpha, .hdr_linear = output->is_hdr()});
        s.damage |= bbox;
        s.scale = 1.0;
    }
};

namespace
{
class stage_instance_t : public wf::scene::render_instance_t
{
    std::shared_ptr<stage_node_t> self;
    stage_node_t::impl *priv;
    std::map<ws_key, std::vector<wf::scene::render_instance_uptr>> instances;
    std::vector<wf::scene::render_instance_uptr> wallpaper_instances;
    std::vector<wf::scene::render_instance_uptr> panel_instances;
    std::vector<wf::scene::render_instance_uptr> floating_instances;
    wf::scene::damage_callback push_damage;

    wf::signal::connection_t<wf::scene::node_damage_signal> on_self_damage =
        [=] (wf::scene::node_damage_signal *ev)
    {
        push_damage(ev->region);
    };

    /* Output-local -> the coordinate system the stage is rendered in (global). */
    wf::geometry_t to_global(wf::geometry_t g)
    {
        auto og = priv->output->get_layout_geometry();
        return {g.x + og.x, g.y + og.y, g.width, g.height};
    }

    const card_t *find_card(ws_key ws)
    {
        for (auto& c : self->params.cards)
        {
            if ((c.ws.x == ws.first) && (c.ws.y == ws.second))
            {
                return &c;
            }
        }

        return nullptr;
    }

    /* Workspace-local box on card @card -> global box on screen. */
    wf::geometry_t card_box(const card_t& card, wf::geometry_t box)
    {
        auto full = priv->output->get_relative_geometry();
        return to_global(wf::scale_box(full, card.rect, box));
    }

  public:
    stage_instance_t(stage_node_t *self, wf::scene::damage_callback push_damage)
    {
        this->self = std::dynamic_pointer_cast<stage_node_t>(self->shared_from_this());
        this->priv = self->priv.get();
        this->push_damage = push_damage;
        self->connect(&on_self_damage);

        for (auto& [key, stream] : priv->streams)
        {
            auto k = key;
            auto damage_child = [this, k] (const wf::regionf_t& damage)
            {
                priv->streams[k].damage |= damage;
                if (auto card = find_card(k))
                {
                    wf::regionf_t screen;
                    for (auto& rect : damage)
                    {
                        screen |= card_box(*card, geometry_from_pixman_box(rect));
                    }

                    this->push_damage(screen);
                }
            };
            stream.node->gen_render_instances(instances[key], damage_child, priv->output);
        }

        auto damage_wallpaper = [this] (const wf::regionf_t& damage)
        {
            priv->wallpaper.damage |= damage;
            if (this->self->params.wallpaper_alpha > 0)
            {
                this->push_damage(this->self->get_bounding_box());
            }
        };
        priv->wallpaper.node->gen_render_instances(wallpaper_instances, damage_wallpaper, priv->output);

        auto damage_panels = [this] (const wf::regionf_t& damage)
        {
            priv->panels.damage |= damage;
            if (this->self->params.panels_alpha > 0)
            {
                auto og = priv->output->get_layout_geometry();
                auto global = damage;
                global += wf::pointf_t{og.x, og.y};
                this->push_damage(global);
            }
        };
        priv->panels.node->gen_render_instances(panel_instances, damage_panels, priv->output);

        if (priv->floating)
        {
            auto damage_floating = [this] (const wf::regionf_t& damage)
            {
                auto og = priv->output->get_layout_geometry();
                auto global = damage;
                global += wf::pointf_t{og.x, og.y};
                this->push_damage(global);
            };
            priv->floating->gen_render_instances(floating_instances, damage_floating, priv->output);
        }
    }

    static double area(const wf::regionf_t& region)
    {
        double sum = 0;
        for (auto& r : region)
        {
            sum += (r.x2 - r.x1) * (r.y2 - r.y1);
        }

        return sum;
    }

    /* Render cards at a lower resolution when they are shown small (from the workspace wall). */
    bool consider_rescale(buffered_stream_t& s, float render_scale, const wf::regionf_t& visible_damage)
    {
        auto bbox = s.node->get_bounding_box();
        render_scale = std::clamp(render_scale, 0.05f, 1.0f);
        const bool rescale_up = (render_scale > 0.5) && (render_scale > s.scale * 1.1);
        const double cost_keep    = area(visible_damage) * (s.scale * s.scale);
        const double cost_rescale = (bbox.width * bbox.height) * (render_scale * render_scale);
        if ((cost_keep > cost_rescale) || rescale_up)
        {
            s.scale = render_scale;
            auto full = s.buffer.get_size();
            int w     = std::clamp((int)std::ceil(render_scale * full.width), 1, full.width);
            int h     = std::clamp((int)std::ceil(render_scale * full.height), 1, full.height);
            s.subbox  = wf::geometry_t{0, 0, (double)w, (double)h};
            s.damage |= bbox;
            return true;
        }

        return false;
    }

    /* Returns whether anything was rendered. */
    bool update_buffer(buffered_stream_t& s, std::vector<wf::scene::render_instance_uptr>& inst,
        float render_scale)
    {
        auto bbox = s.node->get_bounding_box();
        wf::regionf_t todo = s.damage & bbox;
        if (consider_rescale(s, render_scale, todo))
        {
            todo |= bbox;
        }

        if (todo.empty())
        {
            return false;
        }

        wf::render_target_t aux{s.buffer};
        aux.subbuffer = s.subbox;
        aux.geometry  = bbox;
        aux.scale     = priv->output->handle->scale;

        wf::render_pass_params_t params;
        params.instances = &inst;
        params.damage    = todo;
        params.reference_output = priv->output;
        params.target = aux;
        params.flags  = wf::RPASS_EMIT_SIGNALS;
        wf::render_pass_t::run(params);
        s.damage ^= todo;
        return true;
    }

    void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
        const wf::render_target_t& target, wf::regionf_t& damage) override
    {
        auto full = priv->output->get_relative_geometry();
        for (auto& card : self->params.cards)
        {
            auto it = priv->streams.find({card.ws.x, card.ws.y});
            if (it == priv->streams.end())
            {
                continue;
            }

            float scale = std::max(card.rect.width / full.width, card.rect.height / full.height);
            update_buffer(it->second, instances[it->first], scale);
        }

        if (self->params.wallpaper_alpha > 0)
        {
            const bool changed = update_buffer(priv->wallpaper, wallpaper_instances, 1.0f);
            const int levels   = std::clamp(self->params.wallpaper_blur, 0, 8);
            if ((levels > 0) && (changed || (levels != priv->blur_levels)))
            {
                priv->update_blur(levels);
            }
        }

        if (self->params.panels_alpha > 0)
        {
            update_buffer(priv->panels, panel_instances, 1.0f);
        }

        auto our_damage = damage & self->get_bounding_box();
        if (!floating_instances.empty())
        {
            // The floating node is in output-local coordinates, in front of everything else here.
            auto og = priv->output->get_layout_geometry();
            const wf::pointf_t shift{og.x, og.y};
            auto local = our_damage;
            local += -shift;
            auto subtarget = target.translated(-shift);
            for (auto& inst : floating_instances)
            {
                inst->schedule_instructions(instructions, subtarget, local);
            }

            our_damage = local;
            our_damage += shift;
        }

        instructions.push_back(wf::scene::render_instruction_t{
                    .instance = this,
                    .target   = target,
                    .damage   = our_damage,
                });
        damage ^= self->get_bounding_box();
    }

    std::shared_ptr<wf::texture_t> texture_of(buffered_stream_t& s)
    {
        auto tex = wf::texture_t::from_aux(s.buffer);
        tex->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
        if (s.subbox)
        {
            tex->set_source_box(wlr_fbox{s.subbox->x, s.subbox->y, s.subbox->width, s.subbox->height});
        }

        return tex;
    }

    /* Paint the background (base color, wallpaper, dim) into @region, at @alpha. */
    void paint_background(const wf::scene::render_instruction_t& data, const wf::regionf_t& region,
        double alpha, const std::shared_ptr<wf::texture_t>& wallpaper)
    {
        if (region.empty())
        {
            return;
        }

        auto& p = self->params;
        auto screen = self->get_bounding_box();
        auto c = p.base_color;
        data.pass->add_rect({c.r * alpha, c.g * alpha, c.b * alpha, alpha}, data.target, screen, region);
        if (wallpaper && (p.wallpaper_alpha > 0))
        {
            data.pass->add_texture(wallpaper, data.target, screen, region, p.wallpaper_alpha * alpha);
        }

        if (p.dim > 0)
        {
            data.pass->add_rect({0, 0, 0, p.dim * alpha}, data.target, screen, region);
        }
    }

    /* Signed distance from @pt to a rounded rectangle (negative inside). */
    static double sd_round_rect(wf::pointf_t pt, const wf::geometry_t& r, double radius)
    {
        double cx = r.x + r.width / 2, cy = r.y + r.height / 2;
        double qx = std::abs(pt.x - cx) - r.width / 2 + radius;
        double qy = std::abs(pt.y - cy) - r.height / 2 + radius;
        double outside = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0));
        return outside + std::min(std::max(qx, qy), 0.0) - radius;
    }

    /**
     * A rounded stroke of width @w around @win (global coordinates): outer
     * corner radius @radius, inner radius @radius - @w, so it also rounds off
     * the window's corners. Straight parts are plain rectangles; the corners
     * are rasterized per physical pixel with anti-aliasing.
     */
    void draw_frame(const wf::scene::render_instruction_t& data, wf::geometry_t win, double w,
        double radius, wf::color_t c, double scale, const wf::regionf_t& clip)
    {
        wf::geometry_t outer{win.x - w, win.y - w, win.width + 2 * w, win.height + 2 * w};
        const double max_r = std::min(outer.width, outer.height) / 2;
        const double r_out = std::clamp(radius, 0.0, max_r);
        const double r_in  = std::max(0.0, r_out - w);
        const double k     = std::min(std::max(r_out, w), max_r); // corner box size

        const auto premul = [&] (double a)
        {
            return wf::color_t{c.r * c.a * a, c.g * c.a * a, c.b * c.a * a, c.a * a};
        };

        // Straight parts
        wf::regionf_t straight;
        const double hw = std::max(0.0, outer.width - 2 * k), vh = std::max(0.0, outer.height - 2 * k);
        straight |= wf::geometry_t{outer.x + k, outer.y, hw, w};
        straight |= wf::geometry_t{outer.x + k, outer.y + outer.height - w, hw, w};
        straight |= wf::geometry_t{outer.x, outer.y + k, w, vh};
        straight |= wf::geometry_t{outer.x + outer.width - w, outer.y + k, w, vh};
        data.pass->add_rect(premul(1.0), data.target, outer, straight & clip);

        // Corners: coverage of (outer rounded rect - inner rounded rect), in 8 levels.
        constexpr int LEVELS = 8;
        std::vector<wf::regionf_t> levels(LEVELS + 1);
        const double px = 1.0 / scale;
        const int n     = (int)std::ceil(k * scale);
        const wf::pointf_t origins[] = {
            {outer.x, outer.y},
            {outer.x + outer.width - n * px, outer.y},
            {outer.x, outer.y + outer.height - n * px},
            {outer.x + outer.width - n * px, outer.y + outer.height - n * px},
        };
        for (auto& o : origins)
        {
            for (int j = 0; j < n; j++)
            {
                for (int i = 0; i < n; i++)
                {
                    wf::pointf_t center{o.x + (i + 0.5) * px, o.y + (j + 0.5) * px};
                    double in_outer = std::clamp(0.5 - sd_round_rect(center, outer, r_out) * scale, 0.0, 1.0);
                    double in_inner = std::clamp(0.5 - sd_round_rect(center, win, r_in) * scale, 0.0, 1.0);
                    int level = (int)std::round(std::clamp(in_outer - in_inner, 0.0, 1.0) * LEVELS);
                    if (level > 0)
                    {
                        levels[level] |= wf::geometry_t{o.x + i * px, o.y + j * px, px, px};
                    }
                }
            }
        }

        for (int l = 1; l <= LEVELS; l++)
        {
            if (!levels[l].empty())
            {
                data.pass->add_rect(premul((double)l / LEVELS), data.target, outer, levels[l] & clip);
            }
        }
    }

    void render(const wf::scene::render_instruction_t& data) override
    {
        auto& p = self->params;
        std::shared_ptr<wf::texture_t> wallpaper;
        if (p.wallpaper_alpha > 0)
        {
            if ((p.wallpaper_blur > 0) && (priv->blur_levels > 0))
            {
                wallpaper = wf::texture_t::from_aux(priv->blur[0]);
                wallpaper->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
            } else
            {
                wallpaper = texture_of(priv->wallpaper);
            }
        }

        paint_background(data, data.damage, 1.0, wallpaper);

        const double scale = priv->output->handle->scale;
        priv->corners.compute(std::max(0.0, p.radius) * scale);

        for (auto& card : p.cards)
        {
            auto it = priv->streams.find({card.ws.x, card.ws.y});
            if (it == priv->streams.end())
            {
                continue;
            }

            auto g = to_global(card.rect);
            data.pass->add_texture(texture_of(it->second), data.target, g, data.damage);

            // Round the corners by painting the background back over them.
            const double px = 1.0 / scale;
            for (auto& [alpha, rects] : priv->corners.levels)
            {
                wf::regionf_t region;
                for (auto& r : rects)
                {
                    double w = r.width * px, h = r.height * px;
                    double dx = r.x * px, dy = r.y * px;
                    region |= wf::geometry_t{g.x + dx, g.y + dy, w, h};
                    region |= wf::geometry_t{g.x + g.width - dx - w, g.y + dy, w, h};
                    region |= wf::geometry_t{g.x + dx, g.y + g.height - dy - h, w, h};
                    region |= wf::geometry_t{g.x + g.width - dx - w, g.y + g.height - dy - h, w, h};
                }

                paint_background(data, region & data.damage, alpha, wallpaper);
            }
        }

        if (p.frame && (p.frame_width > 0) && (p.frame_color.a > 0))
        {
            // Windows in front of the highlighted one cover its frame.
            wf::regionf_t clip = data.damage;
            for (auto& r : p.frame_occluders)
            {
                clip ^= to_global(r);
            }

            if (!clip.empty())
            {
                draw_frame(data, to_global(*p.frame), p.frame_width, p.frame_radius, p.frame_color, scale,
                    clip);
            }
        }

        if (p.label)
        {
            data.pass->add_texture(p.label, data.target, to_global(p.label_rect), data.damage);
        }

        if (p.panels_alpha > 0)
        {
            data.pass->add_texture(texture_of(priv->panels), data.target,
                to_global(priv->output->get_relative_geometry()), data.damage, std::min(1.0, p.panels_alpha));
        }
    }

    void compute_visibility(wf::output_t *output, wf::regionf_t& visible) override
    {
        if (!floating_instances.empty())
        {
            wf::regionf_t region{priv->output->get_relative_geometry()};
            wf::scene::compute_visibility_from_list(floating_instances, output, region, {0, 0});
        }

        // Windows on the cards count as visible, so clients keep drawing.
        for (auto& [key, inst] : instances)
        {
            wf::regionf_t region{priv->streams[key].node->get_bounding_box()};
            for (auto& ch : inst)
            {
                ch->compute_visibility(output, region);
            }
        }
    }
};
}

stage_node_t::stage_node_t(wf::output_t *output) : node_t(false)
{
    priv = std::make_unique<impl>(output);
}

stage_node_t::~stage_node_t()
{
    if (priv->floating)
    {
        wf::scene::set_node_enabled(priv->floating, true);
    }
}

void stage_node_t::gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
    wf::scene::damage_callback push_damage, wf::output_t *shown_on)
{
    if (shown_on == priv->output)
    {
        instances.push_back(std::make_unique<stage_instance_t>(this, push_damage));
    }
}

wf::geometry_t stage_node_t::get_bounding_box()
{
    return priv->output->get_layout_geometry();
}

std::string stage_node_t::stringify() const
{
    return "overview-stage";
}

void stage_node_t::damage()
{
    wf::scene::damage_node(shared_from_this(), get_bounding_box());
}

void stage_node_t::set_floating(wf::scene::node_ptr node)
{
    if (priv->floating == node)
    {
        return;
    }

    // The floating node is disabled in the scenegraph, so it disappears from the
    // cards (and everywhere else); the stage renders it directly, regardless.
    if (priv->floating)
    {
        wf::scene::set_node_enabled(priv->floating, true);
    }

    priv->floating = node;
    if (node)
    {
        wf::scene::set_node_enabled(node, false);
    }

    // Redraw the cards without / with it.
    for (auto& [_, stream] : priv->streams)
    {
        stream.damage |= stream.node->get_bounding_box();
    }

    // Regenerates the render instances, so the streams pick up the change.
    wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
}
}
