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
    /* Cards keep their width; when they don't fit, the strip scrolls horizontally. */
    static constexpr double CARD = 220;
    /* Thumbnails of minimized windows: their last contents, dimmed (also in Task View). */
    static constexpr float MINIMIZED_ALPHA = .5f;
    double scroll = 0;
    int selected = -1;
    bool close_selected = false, pressed_close = false;
    uint32_t pressed_id = 0;
    std::vector<wf::owned_texture_t> titles;
    std::string font;
    // Popup shadow, border and background: a small image drawn as nine slices (CHROME_BAND
    // logical pixels on each side are its edges), so resizing, scrolling and hovering repaint
    // nothing. Cards are separate textures per state, placed at their scrolled positions.
    std::shared_ptr<wf::texture_t> chrome;
    static constexpr double CHROME_BAND = 40;
    std::shared_ptr<wf::texture_t> card_tex[3]; // normal, hovered, hovered with close button hot
    wf::dimensions_t card_tex_size{0, 0};
    bool card_tex_dark = false;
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
        // Centre the font's line (not this text's: fallback scripts make it taller) on whole
        // pixels, so that every title shares one baseline, lined up with the icon next to it.
        auto metrics = pango_context_get_metrics(pango_layout_get_context(layout), desc, nullptr);
        double line = double(pango_font_metrics_get_ascent(metrics) + pango_font_metrics_get_descent(metrics)) /
            PANGO_SCALE;
        pango_font_metrics_unref(metrics);
        pango_font_description_free(desc);
        pango_layout_set_text(layout, text.c_str(), text.size());
        pango_layout_set_width(layout, width * PANGO_SCALE);
        pango_layout_set_alignment(layout, alignment);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, true);
        cairo_move_to(cr, 0, std::max(0.0, std::round((height - line) / 2.0 * scale) / scale));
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
        double width = std::min(g.width - 24, double(views.size()) * CARD);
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
        scroll = std::clamp(scroll, 0.0, max_scroll());
        chrome.reset();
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
        scroll = 0;
        selected = -1;
        close_selected = pressed_close = false;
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
    double content_width() const { return views.size() * card_width(); }
    double max_scroll() const { return std::max(0.0, content_width() - box.width); }
    bool overflows() const { return max_scroll() > 0.5; }
    void scroll_by(double delta)
    {
        if (closed || closing || !overflows()) return;
        double next = std::clamp(scroll + delta, 0.0, max_scroll());
        if (next == scroll) return;
        scroll = next;
        handle_pointer_motion(wf::get_core().get_cursor_position(), 0);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
    }
    void remove_view(size_t index)
    {
        views.erase(views.begin() + index);
        titles.erase(titles.begin() + index);
        wf::scene::damage_node(shared_from_this(), get_bounding_box());
        auto g = output->get_layout_geometry();
        double width = std::min(g.width - 24, double(views.size()) * CARD);
        box.x = std::clamp(box.x + (box.width - width) / 2, g.x + 12.0, g.x + g.width - width - 12);
        box.width = width;
        from_box = target_box = box;
        scroll = std::clamp(scroll, 0.0, max_scroll());
        selected = -1;
        pressed_id = 0;
        close_selected = false;
        chrome.reset();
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
        hover = [] (bool) {};
        action = [] (int, bool) {};
    }
    size_t count() const { return views.size(); }
    // Fixed width; narrower only when a single card does not fit the output.
    double card_width() const
    {
        return views.size() * CARD > box.width + 0.5 && views.size() > 1 ? CARD :
            box.width / std::max<size_t>(1, views.size());
    }
    // Room for the scrollbar below the cards when they overflow.
    double strip_height() const { return box.height - 16 - (overflows() ? 8 : 0); }
    wf::geometry_t card(size_t i) const
    {
        double width = card_width();
        return {box.x + i * width - scroll + 8, box.y + 8, width - 16, strip_height()};
    }
    // Cards (partly) inside the popup.
    bool card_visible(size_t i) const
    {
        auto c = card(i);
        return c.x + c.width > box.x && c.x < box.x + box.width;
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
        if (!closed && !closing && at.y < input_bottom && p.x >= box.x && p.y >= box.y &&
            p.x < box.x + box.width && p.y < box.y + box.height && p.x < box.x + content_width() - scroll)
            return wf::scene::input_node_t{this, at};
        return {};
    }
    wf::pointer_interaction_t& pointer_interaction() override { return *this; }
    void handle_pointer_enter(wf::pointf_t p) override { if (!closing) hover(true); handle_pointer_motion(p, 0); }
    void handle_pointer_leave() override
    {
        selected = -1;
        close_selected = false;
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
            std::clamp(int((p.x - box.x + scroll) / card_width()), 0, int(count()) - 1);
        close_selected = false;
        if (selected >= 0)
        {
            auto c = close_box(selected);
            close_selected = p.x >= c.x && p.x < c.x + c.width && p.y >= c.y && p.y < c.y + c.height;
        }
        if (old != selected || was_close != close_selected)
        {
                wf::scene::damage_node(shared_from_this(), get_bounding_box());
        }
    }
    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        auto keep_alive = shared_from_this();
        if (closed || closing || ev.button != BTN_LEFT) return;
        handle_pointer_motion(wf::get_core().get_cursor_position(), 0);
        uint32_t id = selected >= 0 && size_t(selected) < count() ? views[selected]->get_id() : 0;
        if (ev.state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            pressed_id = id;
            pressed_close = close_selected;
        } else
        {
            if (id && id == pressed_id && close_selected == pressed_close)
            {
                auto invoke = action;
                invoke(selected, close_selected);
            }
            pressed_id = 0;
        }
    }
    void handle_pointer_axis(const wlr_pointer_axis_event& ev) override
    {
        // Both wheel directions and horizontal touchpad scrolling move the strip.
        if (ev.delta) scroll_by(ev.delta * (ev.source == WL_POINTER_AXIS_SOURCE_WHEEL ? 6 : 1.5));
    }

    void rounded_path(cairo_t *cr, wf::geometry_t r, double radius)
    {
        cairo_new_sub_path(cr);
        cairo_arc(cr, r.x + r.width - radius, r.y + radius, radius, -M_PI/2, 0);
        cairo_arc(cr, r.x + r.width - radius, r.y + r.height - radius, radius, 0, M_PI/2);
        cairo_arc(cr, r.x + radius, r.y + r.height - radius, radius, M_PI/2, M_PI);
        cairo_arc(cr, r.x + radius, r.y + radius, radius, M_PI, 3*M_PI/2);
        cairo_close_path(cr);
    }
    void make_chrome()
    {
        // Only shell decoration is rasterized here; window pixels stay in compositor render targets.
        // A popup of 2 * CHROME_BAND + 2 pixels each way (with its shadow): drawn stretched.
        double scale = std::min(2.0f, output->handle->scale);
        const double size = 2 * CHROME_BAND + 2;
        wf::geometry_t b{12, 12, size - 24, size - 32};
        auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::ceil(size * scale), std::ceil(size * scale));
        auto cr = cairo_create(surface);
        cairo_scale(cr, scale, scale);
        auto fill = [&] (wf::geometry_t r, double radius, double v, double alpha)
        {
            rounded_path(cr, r, radius);
            cairo_set_source_rgba(cr, v, v, v, alpha);
            cairo_fill(cr);
        };
        // Bounded layered shadow approximates the flyout's 0 8px 24px shadow.
        for (int i = 12; i > 0; --i)
            fill({b.x-i, b.y+8-i, b.width+2*i, b.height+2*i}, 8+i, 0, dark ? .035 : .017);
        double fg = dark ? 1 : 0, bg = (dark ? 40.0 : 246.0) / 255;
        fill({b.x-1, b.y-1, b.width+2, b.height+2}, 9, fg, .1);
        fill(b, 8, bg, 1);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        chrome = wf::owned_texture_t{surface}.get_texture();
        cairo_surface_destroy(surface);
    }
    /* A card at its current size: 0 normal, 1 hovered, 2 hovered with the close button hot. */
    std::shared_ptr<wf::texture_t> card_texture(int variant)
    {
        auto c = card(0);
        wf::dimensions_t size{int(std::lround(c.width)), int(std::lround(c.height))};
        if (size != card_tex_size || dark != card_tex_dark)
        {
            for (auto& t : card_tex) t.reset();
            card_tex_size = size;
            card_tex_dark = dark;
        }
        if (card_tex[variant] || size.width <= 0 || size.height <= 0) return card_tex[variant];
        double scale = std::min(2.0f, output->handle->scale);
        auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::ceil(c.width * scale), std::ceil(c.height * scale));
        auto cr = cairo_create(surface);
        cairo_scale(cr, scale, scale);
        auto rounded = [&] (wf::geometry_t r, double radius, double red, double green, double blue, double alpha)
        {
            rounded_path(cr, r, radius);
            cairo_set_source_rgba(cr, red, green, blue, alpha);
            cairo_fill(cr);
        };
        double fg = dark ? 1 : 0, bg = (dark ? 40.0 : 246.0) / 255;
        wf::geometry_t r{0, 0, c.width, c.height};
        rounded(r, 6, fg, fg, fg, dark ? .07 : .06);
        rounded({1, 1, c.width-2, c.height-2}, 5, bg, bg, bg, 1);
        rounded({1, 1, c.width-2, c.height-2}, 5, 1, 1, 1, dark ? .05 : .7);
        if (variant > 0) rounded(r, 6, fg, fg, fg, dark ? .07 : .05);
        wf::geometry_t cb{c.width - 28, 2, 26, 26};
        bool hot = variant == 2;
        if (hot) rounded(cb, 4, .77, .17, .20, 1);
        auto color = foreground();
        cairo_set_source_rgba(cr, hot ? 1 : color.r, hot ? 1 : color.g, hot ? 1 : color.b, 1);
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, cb.x+9, cb.y+9); cairo_line_to(cr, cb.x+17, cb.y+17);
        cairo_move_to(cr, cb.x+17, cb.y+9); cairo_line_to(cr, cb.x+9, cb.y+17);
        cairo_stroke(cr);
        // Generic window icon: no client icon/pixel transport required.
        cairo_set_source_rgba(cr, color.r, color.g, color.b, 1);
        cairo_rectangle(cr, 6, 9, 14, 12);
        cairo_move_to(cr, 6, 13); cairo_line_to(cr, 20, 13);
        cairo_stroke(cr);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        card_tex[variant] = wf::owned_texture_t{surface}.get_texture();
        cairo_surface_destroy(surface);
        return card_tex[variant];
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
            // Rendered again only when the window was damaged or the thumbnail changed size.
            bool dirty = true;
            wf::dimensions_t pixels{0, 0};
            wf::geometry_t rendered_src{0, 0, 0, 0};
        };
        std::vector<std::unique_ptr<source>> sources;
        wf::wl_idle_call more_thumbnails;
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
                auto view = s->view = self->views[i];
                // Minimized windows keep their last contents; render them directly (dimmed).
                if (view->is_mapped())
                    view->get_surface_root_node()->gen_render_instances(s->instances,
                        [this, src = s.get()] (const wf::regionf_t&)
                        { src->dirty = true; damage(self->get_bounding_box()); }, self->output);
                sources.push_back(std::move(s));
            }
        }
        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& region) override
        {
            if (self->closed || self->output->is_inhibited()) return;
            auto ours = region & self->get_bounding_box();
            if (ours.empty()) return;
            // Each thumbnail is a render pass of its window: render them within a small budget
            // per frame (at least one) instead of all in the popup's first frame.
            const auto start = std::chrono::steady_clock::now();
            bool rendered = false, deferred = false;
            for (size_t i = 0; i < sources.size(); ++i)
            {
                auto& s = *sources[i];
                auto view = s.view;
                if (!view->is_mapped() || s.instances.empty() || !self->card_visible(i))
                {
                    s.texture.reset();
                    continue;
                }
                auto src = view->get_surface_root_node()->get_bounding_box();
                if (src.width <= 0 || src.height <= 0) continue;
                auto c = self->card(i);
                double ratio = std::min((c.width - 12) / src.width, (c.height - 44) / src.height);
                double scale = ratio * std::min(2.0f, self->output->handle->scale);
                if (scale <= 0) { s.texture.reset(); continue; }
                wf::dimensions_t pixels{std::max(1, int(std::ceil(src.width * scale))),
                    std::max(1, int(std::ceil(src.height * scale)))};
                s.destination = {c.x + (c.width - src.width * ratio) / 2, c.y + 34,
                    src.width * ratio, src.height * ratio};
                if (s.texture && !s.dirty && pixels == s.pixels && src == s.rendered_src) continue;
                if (rendered && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(3))
                {
                    deferred = true; // keeps its previous texture, if any, until a following frame
                    continue;
                }
                rendered = true;
                if (s.buffer.allocate(pixels, 1.0) == wf::buffer_reallocation_result_t::FAILED)
                {
                    s.texture.reset();
                    continue;
                }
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
                s.dirty = false;
                s.pixels = pixels;
                s.rendered_src = src;
            }
            if (deferred) more_thumbnails.run_once([this] { damage(self->get_bounding_box()); });
            instructions.push_back({.instance = this, .target = target, .damage = ours});
        }
        static wf::color_t premultiply(wf::color_t c) { return {c.r * c.a, c.g * c.a, c.b * c.a, c.a}; }
        /* The popup background, stretched from its small image: corners and edges as painted. */
        void draw_chrome(const wf::scene::render_instruction_t& data, float alpha)
        {
            auto& tex = self->chrome;
            const double size = 2 * CHROME_BAND + 2, B = CHROME_BAND;
            const double t = tex->get_width() / size; // texels per logical pixel
            wf::geometry_t r{self->box.x - 12, self->box.y - 12 + self->offset, self->box.width + 24, self->box.height + 32};
            const double sx[3] = {0, B * t, (size - B) * t}, sw[3] = {B * t, 2 * t, B * t};
            const double dx[3] = {r.x, r.x + B, r.x + r.width - B}, dw[3] = {B, r.width - 2 * B, B};
            const double dy[3] = {r.y, r.y + B, r.y + r.height - B}, dh[3] = {B, r.height - 2 * B, B};
            for (int j = 0; j < 3; j++)
                for (int i = 0; i < 3; i++)
                {
                    if (dw[i] <= 0 || dh[j] <= 0) continue;
                    tex->set_source_box(wlr_fbox{sx[i], sx[j], sw[i], sw[j]});
                    data.pass->add_texture(tex, data.target, {dx[i], dy[j], dw[i], dh[j]}, data.damage, alpha);
                }
            tex->set_source_box({});
        }
        void render(const wf::scene::render_instruction_t& data) override
        {
            if (self->closed || self->output->is_inhibited()) return;
            float alpha = self->opacity;
            if (!self->chrome) self->make_chrome();
            draw_chrome(data, alpha);
            // Cards scrolled partly out of the popup are cut at its edges.
            auto clip = data.damage & wf::geometry_t{self->box.x + 1, self->box.y + self->offset,
                self->box.width - 2, self->box.height};
            auto clipped = [&] (std::shared_ptr<wf::texture_t> tex, wf::geometry_t rect, float a)
            {
                rect.y += self->offset;
                if (tex) data.pass->add_texture(tex, data.target, rect, clip, a);
            };
            for (size_t i = 0; i < self->count(); ++i)
            {
                if (!self->card_visible(i)) continue;
                int variant = (self->selected == int(i)) ? (self->close_selected ? 2 : 1) : 0;
                clipped(self->card_texture(variant), self->card(i), alpha);
            }
            if (self->overflows())
            {
                // Scrollbar: track and thumb below the cards.
                auto& b = self->box;
                double track = b.width - 32, thumb = std::max(24.0, track * b.width / self->content_width());
                double x = b.x + 16 + (track - thumb) * self->scroll / self->max_scroll();
                auto fg = self->foreground();
                fg.a = .08 * alpha;
                data.pass->add_rect(premultiply(fg), data.target, {b.x + 16, b.y + b.height - 9 + self->offset, track, 3}, data.damage);
                fg.a = (self->dark ? .4 : .35) * alpha;
                data.pass->add_rect(premultiply(fg), data.target, {x, b.y + b.height - 9 + self->offset, thumb, 3}, data.damage);
            }
            alpha *= self->content_fade();
            for (size_t i = 0; i < sources.size() && i < self->count(); ++i)
            {
                if (!self->card_visible(i)) continue;
                auto c = self->card(i);
                auto& s = *sources[i];
                auto& title = self->titles[i];
                auto size = title.get_size();
                float scale = std::min(2.0f, self->output->handle->scale);
                clipped(title.get_texture(), {c.x + 26, c.y + 3, size.width / scale, size.height / scale}, alpha);
                if (s.texture) clipped(s.texture, s.destination, alpha * (s.view->minimized ? MINIMIZED_ALPHA : 1));
                else if (c.height >= 72)
                {
                    // Title and generic glyph remain visible without unminimizing for a frame.
                    auto fg = self->foreground(); fg.a = .5 * alpha;
                    wf::geometry_t icon{c.x + c.width/2 - 20, c.y + c.height/2 + self->offset, 40, 2};
                    data.pass->add_rect(fg, data.target, icon, clip);
                    icon.height = 28; icon.width = 2;
                    data.pass->add_rect(fg, data.target, icon, clip);
                    icon.x += 38;
                    data.pass->add_rect(fg, data.target, icon, clip);
                    icon.x -= 38; icon.y += 26; icon.width = 40; icon.height = 2;
                    data.pass->add_rect(fg, data.target, icon, clip);
                }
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
