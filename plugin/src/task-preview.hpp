#pragma once

#include <wayfire/scene-render.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace wfde
{
/* Ordinary compositor UI: never exports pixels or draws outside the scene. */
class preview_node : public wf::scene::node_t, public wf::pointer_interaction_t
{
  public:
    struct closed_signal {};
    bool closed = false, closing = false, animations, dark;
    wf::output_t *output;
    wf::geometry_t box, from_box{}, target_box{};
    std::vector<wayfire_toplevel_view> views;
    std::function<void(int, bool)> action;
    std::function<void(bool)> hover;
    size_t page = 0, per_page;
    int selected = -1;
    bool close_selected = false, pressed_close = false;
    uint32_t pressed_id = 0;
    bool pressed_page = false;
    std::vector<wf::owned_texture_t> titles;
    std::string font;
    wf::owned_texture_t page_label;
    std::shared_ptr<wf::texture_t> chrome;
    float opacity = 1, close_opacity = 1, content_opacity = 1;
    double offset = 0, close_offset = 0, input_bottom = 0;
    bool relocating = false;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();

    preview_node(wf::output_t *out, wf::geometry_t anchor,
        std::vector<wayfire_toplevel_view> windows, bool dark, bool animations, const std::string& font) :
        node_t(false), animations(animations), dark(dark), output(out), views(std::move(windows)), font(font)
    {
        configure(anchor);
        from_box = target_box = box;
        if (animations) { opacity = 0; offset = 40; }
    }

    wf::owned_texture_t render_text(const std::string& text, int width, int height,
        PangoAlignment alignment = PANGO_ALIGN_LEFT)
    {
        float scale = std::min(2.0f, output->handle->scale);
        auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            std::ceil(width * scale), std::ceil(height * scale));
        auto cr = cairo_create(surface);
        cairo_scale(cr, scale, scale);
        auto layout = pango_cairo_create_layout(cr);
        auto desc = pango_font_description_from_string(font.c_str());
        pango_cairo_context_set_resolution(pango_layout_get_context(layout), 96);
        pango_layout_set_font_description(layout, desc);
        pango_font_description_free(desc);
        pango_layout_set_text(layout, text.c_str(), text.size());
        pango_layout_set_width(layout, width * PANGO_SCALE);
        pango_layout_set_alignment(layout, alignment);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, true);
        auto color = foreground();
        cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        wf::owned_texture_t texture{surface};
        cairo_surface_destroy(surface);
        return texture;
    }

    void configure(wf::geometry_t anchor)
    {
        titles.clear();
        auto g = output->get_layout_geometry();
        input_bottom = g.y + anchor.y;
        per_page = std::min<size_t>(4, std::max(1, int(g.width - 24) / 220));
        double width = std::min(g.width - 24, double(std::min(per_page, views.size()) * 220));
        double height = std::min(180.0, anchor.y - 20);
        box = {g.x + std::clamp(anchor.x + anchor.width / 2 - width / 2, 12.0, g.width - width - 12),
            g.y + anchor.y - height - 12, width, height};
        for (auto view : views)
        {
            auto title = (view->get_title().empty() ? view->get_app_id() : view->get_title()).substr(0, 512);
            while (!title.empty() && !g_utf8_validate(title.c_str(), title.size(), nullptr)) title.pop_back();
            auto text = render_text(title.empty() ? "Application" : title, card_width() - 76, 24);
            titles.push_back(std::move(text));
        }
        update_page_label();
    }

    void retarget(wf::geometry_t anchor, std::vector<wayfire_toplevel_view> windows,
        bool new_dark, bool new_animations, const std::string& new_font)
    {
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        auto drawn = box;
        float fade = content_fade();
        bool changed = views != windows || dark != new_dark || font != new_font;
        views = std::move(windows);
        dark = new_dark;
        animations = new_animations;
        font = new_font;
        page = 0;
        selected = -1;
        close_selected = pressed_close = pressed_page = false;
        pressed_id = 0;
        configure(anchor);
        target_box = box;
        from_box = drawn;
        box = animations ? drawn : target_box;
        close_opacity = animations ? opacity : 1;
        close_offset = animations ? offset : 0;
        content_opacity = animations ? (changed && fade >= 1 ? .35 : fade) : 1;
        relocating = true;
        closing = false;
        started = std::chrono::steady_clock::now();
        // Refresh render sources immediately: no old window remains a click/render target.
        wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
        animate();
    }

    wf::color_t foreground() const { return dark ? wf::color_t{1, 1, 1, 1} : wf::color_t{.106, .106, .106, 1}; }
    // CSS cubic-bezier timing, including its non-linear time coordinate.
    static double ease(double t, double x1, double y1, double x2, double y2)
    {
        auto bezier = [] (double s, double a, double b)
        { return 3 * (1-s) * (1-s) * s * a + 3 * (1-s) * s * s * b + s*s*s; };
        double lo = 0, hi = 1;
        for (int i = 0; i < 16; ++i)
        {
            double mid = (lo + hi) / 2;
            if (bezier(mid, x1, x2) < t) lo = mid; else hi = mid;
        }
        return bezier((lo + hi) / 2, y1, y2);
    }
    bool animate()
    {
        double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        double t = animations ? std::min(1.0, elapsed / (closing ? 120 : relocating ? 180 : 250)) : 1;
        double p = t >= 1 ? 1 : closing ? ease(t, 0, 0, .58, 1) : ease(t, .1, .9, .2, 1);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        opacity = closing ? close_opacity * (1-p) : relocating ? close_opacity + (1-close_opacity)*p : p;
        offset = closing ? close_offset + 6*p : relocating ? close_offset*(1-p) : 40*(1-p);
        if (relocating && !closing)
        {
            box = {from_box.x + (target_box.x-from_box.x)*p,
                from_box.y + (target_box.y-from_box.y)*p,
                from_box.width + (target_box.width-from_box.width)*p,
                from_box.height + (target_box.height-from_box.height)*p};
            chrome.reset();
        }
        wf::scene::update(shared_from_this(), wf::scene::update_flag::INPUT_STATE);
        if (!closing) handle_pointer_motion(wf::get_core().get_cursor_position(), 0);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        return t < 1;
    }
    float content_fade() const
    {
        if (!animations) return 1;
        if (closing) return content_opacity;
        double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return content_opacity + (1-content_opacity)*std::min(1.0, elapsed/180);
    }
    void begin_close()
    {
        content_opacity = content_fade();
        closing = true;
        selected = -1;
        close_selected = false;
        close_opacity = opacity;
        close_offset = offset;
        started = std::chrono::steady_clock::now();
        // Input is disabled during the visual tail; callbacks survive a hover retarget.
        wf::scene::update(shared_from_this(), wf::scene::update_flag::INPUT_STATE);
    }
    void update_page_label()
    {
        chrome.reset();
        if (views.size() <= per_page) return;
        page_label = render_text("Next windows  ·  " + std::to_string(page + 1) + "–" +
            std::to_string(page + count()) + " / " + std::to_string(views.size()),
            std::min(300, int(box.width - 16)), 22, PANGO_ALIGN_CENTER);
    }
    void turn_page(bool forward)
    {
        if (closed || closing || views.size() <= per_page) return;
        page = forward ? (page + per_page < views.size() ? page + per_page : 0) :
            (page >= per_page ? page - per_page : ((views.size() - 1) / per_page) * per_page);
        selected = -1;
        close_selected = false;
        update_page_label();
        wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
    }
    void remove_view(size_t index)
    {
        views.erase(views.begin() + index);
        titles.erase(titles.begin() + index);
        page = views.empty() ? 0 : std::min(page, ((views.size() - 1) / per_page) * per_page);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        auto g = output->get_layout_geometry();
        double width = std::min(g.width - 24, double(std::min(per_page, views.size()) * 220));
        box.x = std::clamp(box.x + (box.width - width) / 2, g.x + 12.0, g.x + g.width - width - 12);
        box.width = width;
        from_box = target_box = box;
        selected = -1;
        pressed_id = 0;
        pressed_page = false;
        close_selected = false;
        update_page_label();
        wf::scene::update(shared_from_this(), wf::scene::update_flag::CHILDREN_LIST);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
    }
    void dismiss()
    {
        closed = true;
        closed_signal signal;
        emit(&signal);
        titles.clear();
        chrome.reset();
        page_label = wf::owned_texture_t{};
        hover = [] (bool) {};
        action = [] (int, bool) {};
    }
    size_t count() const { return std::min(per_page, views.size() - page); }
    double card_width() const { return box.width / std::max<size_t>(1, std::min(per_page, views.size())); }
    wf::geometry_t card(size_t i) const
    {
        double width = card_width();
        return {box.x + i * width + 8, box.y + 8, width - 16,
            box.height - 16 - (views.size() > per_page ? 24 : 0)};
    }
    wf::geometry_t close_box(size_t i) const
    {
        auto c = card(i);
        return {c.x + c.width - 28, c.y + 2, 26, 26};
    }
    wf::geometry_t get_bounding_box() override { return {box.x - 12, box.y - 12, box.width + 24, box.height + 76}; }
    std::string stringify() const override { return "wfde-task-preview"; }
    std::optional<wf::scene::input_node_t> find_node_at(const wf::pointf_t& at) override
    {
        auto p = at;
        p.y -= offset;
        // The opening slide must never intercept clicks on its owning taskbar icon.
        if (!closed && !closing && at.y < input_bottom && p.x >= box.x && p.y >= box.y && p.x < box.x + box.width && p.y < box.y + box.height &&
            (p.x < box.x + count() * card_width() || (views.size() > per_page && p.y >= box.y + box.height - 24)))
            return wf::scene::input_node_t{this, at};
        return {};
    }
    wf::pointer_interaction_t& pointer_interaction() override { return *this; }
    void handle_pointer_enter(wf::pointf_t p) override { if (!closing) hover(true); handle_pointer_motion(p, 0); }
    void handle_pointer_leave() override
    {
        selected = -1;
        close_selected = false;
        chrome.reset();
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        if (!closing) hover(false);
    }
    void handle_pointer_motion(wf::pointf_t p, uint32_t) override
    {
        int old = selected;
        bool was_close = close_selected;
        bool inside = bool(find_node_at(p));
        p.y -= offset;
        selected = !inside ? -1 :
            (views.size() > per_page && p.y >= box.y + box.height - 24 ? -2 :
             std::clamp(int((p.x - box.x) / card_width()), 0, int(count()) - 1));
        close_selected = false;
        if (selected >= 0)
        {
            auto c = close_box(selected);
            close_selected = p.x >= c.x && p.x < c.x + c.width && p.y >= c.y && p.y < c.y + c.height;
        }
        if (old != selected || was_close != close_selected)
        {
            chrome.reset();
            wf::scene::damage_node(shared_from_this(), get_bounding_box());
        }
    }
    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        auto keep_alive = shared_from_this();
        if (closed || closing || ev.button != BTN_LEFT) return;
        handle_pointer_motion(wf::get_core().get_cursor_position(), 0);
        uint32_t id = selected >= 0 && size_t(selected) < count() ? views[page + selected]->get_id() : 0;
        if (ev.state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            pressed_id = id;
            pressed_close = close_selected;
            pressed_page = selected == -2;
        } else
        {
            if (selected == -2 && pressed_page) turn_page(true);
            else if (id && id == pressed_id && close_selected == pressed_close)
            {
                auto invoke = action;
                invoke(page + selected, close_selected);
            }
            pressed_id = 0;
            pressed_page = false;
        }
    }
    void handle_pointer_axis(const wlr_pointer_axis_event& ev) override
    {
        if (ev.delta) turn_page(ev.delta > 0);
    }

    void make_chrome()
    {
        // Only shell decoration is rasterized here; window pixels stay in compositor render targets.
        double scale = std::min(2.0f, output->handle->scale);
        auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            std::ceil((box.width + 24) * scale), std::ceil((box.height + 32) * scale));
        auto cr = cairo_create(surface);
        cairo_scale(cr, scale, scale);
        cairo_translate(cr, 12 - box.x, 12 - box.y);
        auto rounded = [&] (wf::geometry_t r, double radius, double red, double green, double blue, double alpha)
        {
            cairo_new_sub_path(cr);
            cairo_arc(cr, r.x + r.width - radius, r.y + radius, radius, -M_PI/2, 0);
            cairo_arc(cr, r.x + r.width - radius, r.y + r.height - radius, radius, 0, M_PI/2);
            cairo_arc(cr, r.x + radius, r.y + r.height - radius, radius, M_PI/2, M_PI);
            cairo_arc(cr, r.x + radius, r.y + radius, radius, M_PI, 3*M_PI/2);
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, red, green, blue, alpha);
            cairo_fill(cr);
        };
        // Bounded layered shadow approximates the flyout's 0 8px 24px shadow.
        for (int i = 12; i > 0; --i)
            rounded({box.x-i, box.y+8-i, box.width+2*i, box.height+2*i}, 8+i, 0, 0, 0, dark ? .035 : .017);
        double fg = dark ? 1 : 0, bg = (dark ? 40.0 : 246.0) / 255;
        rounded({box.x-1, box.y-1, box.width+2, box.height+2}, 9, fg, fg, fg, .1);
        rounded(box, 8, bg, bg, bg, 1);
        for (size_t i = 0; i < count(); ++i)
        {
            auto c = card(i);
            rounded(c, 6, fg, fg, fg, dark ? .07 : .06);
            rounded({c.x+1, c.y+1, c.width-2, c.height-2}, 5, bg, bg, bg, 1);
            rounded({c.x+1, c.y+1, c.width-2, c.height-2}, 5, 1, 1, 1, dark ? .05 : .7);
            if (selected == int(i)) rounded(c, 6, fg, fg, fg, dark ? .07 : .05);
            auto cb = close_box(i);
            bool hot = selected == int(i) && close_selected;
            if (hot) rounded(cb, 4, .77, .17, .20, 1);
            auto color = foreground();
            cairo_set_source_rgba(cr, hot ? 1 : color.r, hot ? 1 : color.g, hot ? 1 : color.b, 1);
            cairo_set_line_width(cr, 1.5);
            cairo_move_to(cr, cb.x+9, cb.y+9); cairo_line_to(cr, cb.x+17, cb.y+17);
            cairo_move_to(cr, cb.x+17, cb.y+9); cairo_line_to(cr, cb.x+9, cb.y+17);
            cairo_stroke(cr);
            // Generic window icon: no client icon/pixel transport required.
            cairo_rectangle(cr, c.x+6, c.y+9, 14, 12);
            cairo_move_to(cr, c.x+6, c.y+13); cairo_line_to(cr, c.x+20, c.y+13);
            cairo_stroke(cr);
        }
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        chrome = wf::owned_texture_t{surface}.get_texture();
        cairo_surface_destroy(surface);
    }

    class instance : public wf::scene::render_instance_t
    {
        std::shared_ptr<preview_node> self;
        wf::scene::damage_callback damage;
        struct source
        {
            wayfire_toplevel_view view;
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
                auto view = s->view = self->views[self->page + i];
                if (view->is_mapped() && !view->minimized)
                    view->get_surface_root_node()->gen_render_instances(s->instances,
                        [this] (const wf::regionf_t&) { damage(self->get_bounding_box()); }, self->output);
                sources.push_back(std::move(s));
            }
        }
        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& region) override
        {
            if (self->closed || self->output->is_inhibited()) return;
            auto ours = region & self->get_bounding_box();
            if (ours.empty()) return;
            for (size_t i = 0; i < sources.size(); ++i)
            {
                auto& s = *sources[i];
                auto view = s.view;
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
                s.destination = {c.x + (c.width - src.width * ratio) / 2, c.y + 34,
                    src.width * ratio, src.height * ratio};
            }
            instructions.push_back({.instance = this, .target = target, .damage = ours});
        }
        void render(const wf::scene::render_instruction_t& data) override
        {
            if (self->closed || self->output->is_inhibited()) return;
            float alpha = self->opacity;
            auto texture = [&] (std::shared_ptr<wf::texture_t> tex, wf::geometry_t rect)
            {
                rect.y += self->offset;
                if (tex) data.pass->add_texture(tex, data.target, rect, data.damage, alpha);
            };
            if (!self->chrome) self->make_chrome();
            texture(self->chrome, {self->box.x-12, self->box.y-12, self->box.width+24, self->box.height+32});
            alpha *= self->content_fade();
            for (size_t i = 0; i < sources.size() && i < self->count(); ++i)
            {
                auto c = self->card(i);
                auto& s = *sources[i];
                auto& title = self->titles[self->page + i];
                auto size = title.get_size();
                float scale = std::min(2.0f, self->output->handle->scale);
                texture(title.get_texture(), {c.x + 26, c.y + 4, size.width / scale, size.height / scale});
                if (s.texture) texture(s.texture, s.destination);
                else if (c.height >= 72)
                {
                    // Title and generic glyph remain visible without unminimizing for a frame.
                    auto fg = self->foreground(); fg.a = .5 * alpha;
                    wf::geometry_t icon{c.x + c.width/2 - 20, c.y + c.height/2 + self->offset, 40, 2};
                    data.pass->add_rect(fg, data.target, icon, data.damage);
                    icon.height = 28; icon.width = 2;
                    data.pass->add_rect(fg, data.target, icon, data.damage);
                    icon.x += 38;
                    data.pass->add_rect(fg, data.target, icon, data.damage);
                    icon.x -= 38; icon.y += 26; icon.width = 40; icon.height = 2;
                    data.pass->add_rect(fg, data.target, icon, data.damage);
                }
            }
            if (self->views.size() > self->per_page)
            {
                double width = std::min(300, int(self->box.width - 16));
                texture(self->page_label.get_texture(),
                    {self->box.x + (self->box.width - width) / 2,
                     self->box.y + self->box.height - 23, width, 22});
            }
        }
        void compute_visibility(wf::output_t *output, wf::regionf_t& visible) override
        {
            for (auto& s : sources)
            {
                wf::regionf_t region{s->view->get_surface_root_node()->get_bounding_box()};
                for (auto& child : s->instances) child->compute_visibility(output, region);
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
