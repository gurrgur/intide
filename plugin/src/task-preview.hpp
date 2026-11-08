#pragma once

#include <wayfire/scene-render.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>

namespace wfde
{
/* Ordinary compositor UI: never exports pixels or draws outside the scene. */
class preview_node : public wf::scene::node_t, public wf::pointer_interaction_t
{
  public:
    struct closed_signal {};
    bool closed = false;
    wf::output_t *output;
    wf::geometry_t box;
    std::vector<wayfire_toplevel_view> views;
    std::function<void(int)> action;
    std::function<void(bool)> hover;
    size_t page = 0, per_page;
    int selected = -1;
    std::vector<std::shared_ptr<wf::texture_t>> titles;
    std::vector<wf::dimensions_t> title_sizes;
    wf::cairo_text_t page_label;

    preview_node(wf::output_t *out, wf::geometry_t anchor,
        std::vector<wayfire_toplevel_view> windows) : node_t(false), output(out), views(std::move(windows))
    {
        auto g = output->get_layout_geometry();
        per_page = std::min<size_t>(4, std::max(1, int(g.width - 16) / 220));
        double width = std::min(g.width - 16, double(std::min(per_page, views.size()) * 220));
        double height = std::min(180.0, anchor.y - 8);
        box = {g.x + std::clamp(anchor.x + anchor.width / 2 - width / 2, 8.0, g.width - width - 8),
            g.y + anchor.y - height - 6, width, height};
        for (auto view : views)
        {
            wf::cairo_text_t text;
            wf::cairo_text_t::params params(12, {0.12, 0.13, 0.16, 1}, {1, 1, 1, 1},
                std::min(2.0f, output->handle->scale), {204, 28}, true, true);
            auto title = (view->get_title().empty() ? view->get_app_id() : view->get_title()).substr(0, 512);
            while (!title.empty() && !g_utf8_validate(title.c_str(), title.size(), nullptr)) title.pop_back();
            text.render_text(title.empty() ? "Application" : title, params);
            titles.push_back(text.get_texture());
            title_sizes.push_back(text.get_size());
        }
        update_page_label();
    }

    void update_page_label()
    {
        if (views.size() <= per_page) return;
        page_label.render_text("Next windows  ·  " + std::to_string(page + 1) + "–" +
            std::to_string(page + count()) + " / " + std::to_string(views.size()),
            wf::cairo_text_t::params(11, {0.12, 0.13, 0.16, 1}, {1, 1, 1, 1}, 1,
                {std::min(300, int(box.width - 8)), 22}, true, true));
    }
    void turn_page(bool forward)
    {
        if (views.size() <= per_page) return;
        page = forward ? (page + per_page < views.size() ? page + per_page : 0) :
            (page >= per_page ? page - per_page : ((views.size() - 1) / per_page) * per_page);
        selected = -1;
        update_page_label();
        wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
        wf::scene::damage_node(shared_from_this(), box);
    }

    void dismiss()
    {
        closed = true;
        closed_signal signal;
        emit(&signal);
        titles.clear();
        title_sizes.clear();
        page_label = wf::cairo_text_t{};
        hover = [] (bool) {};
        action = [] (int) {};
    }
    size_t count() const { return std::min(per_page, views.size() - page); }
    double card_width() const { return box.width / std::min(per_page, views.size()); }
    wf::geometry_t card(size_t i) const
    {
        double width = card_width();
        return {box.x + i * width + 4, box.y + 4, width - 8,
            box.height - 8 - (views.size() > per_page ? 24 : 0)};
    }
    wf::geometry_t get_bounding_box() override { return box; }
    std::string stringify() const override { return "wfde-task-preview"; }
    std::optional<wf::scene::input_node_t> find_node_at(const wf::pointf_t& at) override
    {
        if (!closed && at.x >= box.x && at.y >= box.y && at.x < box.x + box.width && at.y < box.y + box.height &&
            (at.x < box.x + count() * card_width() || (views.size() > per_page && at.y >= box.y + box.height - 24)))
            return wf::scene::input_node_t{this, at};
        return {};
    }
    wf::pointer_interaction_t& pointer_interaction() override { return *this; }
    void handle_pointer_enter(wf::pointf_t p) override { hover(true); handle_pointer_motion(p, 0); }
    void handle_pointer_leave() override
    {
        selected = -1;
        wf::scene::damage_node(shared_from_this(), box);
        hover(false);
    }
    void handle_pointer_motion(wf::pointf_t p, uint32_t) override
    {
        selected = !find_node_at(p) ? -1 :
            (views.size() > per_page && p.y >= box.y + box.height - 24 ? -2 :
             std::clamp(int((p.x - box.x) / card_width()), 0, int(count()) - 1));
        wf::scene::damage_node(shared_from_this(), box);
    }
    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        auto keep_alive = shared_from_this();
        if (ev.button == BTN_LEFT && ev.state == WL_POINTER_BUTTON_STATE_RELEASED)
        {
            if (selected == -2) turn_page(true);
            else if (selected >= 0)
            {
                auto activate = action;
                activate(page + selected);
            }
        }
    }
    void handle_pointer_axis(const wlr_pointer_axis_event& ev) override
    {
        if (ev.delta) turn_page(ev.delta > 0);
    }

    class instance : public wf::scene::render_instance_t
    {
        std::shared_ptr<preview_node> self;
        wf::scene::damage_callback damage;
        struct source
        {
            std::vector<wf::scene::render_instance_uptr> instances;
            wf::auxilliary_buffer_t buffer;
            std::shared_ptr<wf::texture_t> texture;
            wf::geometry_t destination;
        };
        std::vector<std::unique_ptr<source>> sources;
        wf::signal::connection_t<closed_signal> on_close = [this] (auto*) { sources.clear(); };
        wf::signal::connection_t<wf::scene::node_damage_signal> changed = [this] (auto *ev)
        { damage(ev->region); };
      public:
        instance(preview_node *node, wf::scene::damage_callback cb) :
            self(std::static_pointer_cast<preview_node>(node->shared_from_this())), damage(cb)
        {
            self->connect(&changed);
            self->connect(&on_close);
            for (size_t i = 0; i < self->count(); ++i)
            {
                auto s = std::make_unique<source>();
                auto view = self->views[self->page + i];
                if (view->is_mapped() && !view->minimized)
                    view->get_surface_root_node()->gen_render_instances(s->instances,
                        [this] (const wf::regionf_t&) { damage(self->box); }, self->output);
                sources.push_back(std::move(s));
            }
        }
        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& region) override
        {
            if (self->closed) return;
            auto ours = region & self->box;
            if (ours.empty()) return;
            for (size_t i = 0; i < sources.size(); ++i)
            {
                auto& s = *sources[i];
                auto view = self->views[self->page + i];
                s.texture.reset();
                if (!view->is_mapped() || view->minimized || s.instances.empty()) continue;
                auto src = view->get_surface_root_node()->get_bounding_box();
                if (src.width <= 0 || src.height <= 0) continue;
                auto c = self->card(i);
                double ratio = std::min((c.width - 12) / src.width, (c.height - 44) / src.height);
                double scale = ratio * std::min(2.0f, self->output->handle->scale);
                if (scale <= 0) continue;
                wf::dimensions_t pixels{std::max(1, int(std::ceil(src.width * scale))),
                    std::max(1, int(std::ceil(src.height * scale)))};
                // Allocate only card-sized targets, never full-resolution window intermediates.
                if (s.buffer.allocate(pixels, 1.0) == wf::buffer_reallocation_result_t::FAILED) continue;
                wf::render_target_t dest{s.buffer};
                dest.geometry = src;
                dest.scale = scale;
                wf::render_pass_params_t params;
                params.instances = &s.instances;
                params.target = dest;
                params.damage = src;
                params.reference_output = self->output;
                params.background_color = {0, 0, 0, 0};
                params.flags = wf::RPASS_CLEAR_BACKGROUND;
                wf::render_pass_t::run(params);
                s.texture = wf::texture_t::from_aux(s.buffer);
                s.texture->set_source_box(wlr_fbox{0, 0, double(pixels.width), double(pixels.height)});
                s.texture->set_filter_mode(WLR_SCALE_FILTER_BILINEAR);
                s.destination = {c.x + (c.width - src.width * ratio) / 2, c.y + 32,
                    src.width * ratio, src.height * ratio};
            }
            instructions.push_back({.instance = this, .target = target, .damage = ours});
        }
        void render(const wf::scene::render_instruction_t& data) override
        {
            if (self->closed) return;
            data.pass->add_rect({0.12, 0.13, 0.16, 1}, data.target, self->box, data.damage);
            for (size_t i = 0; i < sources.size(); ++i)
            {
                auto c = self->card(i);
                auto& s = *sources[i];
                data.pass->add_rect(self->selected == int(i) ? wf::color_t{0.27, 0.29, 0.34, 1} :
                    wf::color_t{0.19, 0.20, 0.23, 1}, data.target, c, data.damage);
                auto title = self->titles[self->page + i];
                auto size = self->title_sizes[self->page + i];
                double ratio = std::min((c.width - 8) / size.width, 26.0 / size.height);
                if (title) data.pass->add_texture(title, data.target,
                    {c.x + 4, c.y + 2, size.width * ratio, size.height * ratio}, data.damage);
                if (s.texture) data.pass->add_texture(s.texture, data.target, s.destination, data.damage);
                else if (c.height >= 72)
                {
                    // Generic window glyph plus title; never unminimize merely to get a frame.
                    wf::geometry_t icon{c.x + c.width / 2 - 20, c.y + c.height / 2 - 10, 40, 32};
                    data.pass->add_rect({0.55, 0.60, 0.70, 1}, data.target, icon, data.damage);
                    data.pass->add_rect({0.19, 0.20, 0.23, 1}, data.target,
                        {icon.x + 2, icon.y + 7, 36, 23}, data.damage);
                }
            }
            if (self->views.size() > self->per_page)
            {
                auto size = self->page_label.get_size();
                data.pass->add_texture(self->page_label.get_texture(), data.target,
                    {self->box.x + (self->box.width - size.width) / 2,
                     self->box.y + self->box.height - 23, double(size.width), double(size.height)}, data.damage);
            }
        }
        void compute_visibility(wf::output_t *output, wf::regionf_t& visible) override
        {
            for (size_t i = 0; i < sources.size(); ++i)
            {
                wf::regionf_t region{self->views[self->page + i]->get_surface_root_node()->get_bounding_box()};
                for (auto& child : sources[i]->instances) child->compute_visibility(output, region);
            }
        }
    };
    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback damage, wf::output_t *shown_on) override
    {
        if (!closed && shown_on == output) instances.push_back(std::make_unique<instance>(this, damage));
    }
};
}
