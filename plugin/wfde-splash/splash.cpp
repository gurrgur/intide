#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>

#include <librsvg/rsvg.h>
#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/output.hpp>
#include <wayfire/per-output-plugin.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/render-manager.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/view.hpp>

#include "splash-logo.hpp"

namespace
{
constexpr double RED = 17 / 255.0, GREEN = 22 / 255.0, BLUE = 34 / 255.0;
using clock_t = std::chrono::steady_clock;

constexpr double INTRO_MS = 180, MIN_VISIBLE_MS = 390, REVEAL_MS = 220;
constexpr int ART_SIZE = 256;

using surface_ptr = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;

surface_ptr make_canvas()
{
    return {cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ART_SIZE, ART_SIZE), cairo_surface_destroy};
}

struct spinner_t
{
    // Pivots in the original logo's normalized viewport, in SVG paint order.
    static constexpr const char *ids[] = {"#left-triangle", "#right-triangle", "#center-triangle"};
    static constexpr double x[] = {.29, .71, .50}, y[] = {.52, .52, .40};
    std::array<surface_ptr, 3> pieces{make_canvas(), make_canvas(), make_canvas()};
    surface_ptr canvas = make_canvas();

    spinner_t()
    {
        auto handle = rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(splash_logo),
            sizeof(splash_logo) - 1, nullptr);
        if (handle)
        {
            const RsvgRectangle viewport{0, 0, ART_SIZE, ART_SIZE};
            for (size_t i = 0; i < pieces.size(); ++i)
            {
                auto cr = cairo_create(pieces[i].get());
                rsvg_handle_render_layer(handle, cr, ids[i], &viewport, nullptr);
                cairo_destroy(cr);
            }

            g_object_unref(handle);
        }
    }

    std::shared_ptr<wf::texture_t> draw(double elapsed, double unfurl, double alpha)
    {
        auto cr = cairo_create(canvas.get());
        cairo_set_source_rgb(cr, RED, GREEN, BLUE);
        cairo_paint(cr);
        cairo_scale(cr, ART_SIZE, ART_SIZE);
        cairo_push_group(cr);
        for (size_t i = 0; i < pieces.size(); ++i)
        {
            const double angle = 2 * M_PI * (elapsed / 1100 + (2 - i) / 3.0) - M_PI / 2;
            const double orbit_x = .5 + .25 * std::cos(angle), orbit_y = .5 + .25 * std::sin(angle);
            const double scale = .78 - .13 * unfurl;
            cairo_save(cr);
            cairo_translate(cr, .5 + (x[i] - .5) * .78 * (1 - unfurl) + (orbit_x - .5) * unfurl,
                .5 + (y[i] - .5) * .78 * (1 - unfurl) + (orbit_y - .5) * unfurl);
            cairo_rotate(cr, .72 * std::sin(angle) * unfurl);
            cairo_scale(cr, scale / ART_SIZE, scale / ART_SIZE);
            cairo_set_source_surface(cr, pieces[i].get(), -x[i] * ART_SIZE, -y[i] * ART_SIZE);
            cairo_paint(cr);
            cairo_restore(cr);
        }

        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, alpha);
        cairo_destroy(cr);
        cairo_surface_flush(canvas.get());
        return wf::owned_texture_t(canvas.get()).get_texture();
    }
};

double ease(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

class splash_node_t : public wf::scene::node_t
{
    wf::output_t *output;
    spinner_t spinner;
    std::shared_ptr<wf::texture_t> logo;

    struct instance_t : wf::scene::simple_render_instance_t<splash_node_t>
    {
        using simple_render_instance_t::simple_render_instance_t;

        void render(const wf::scene::render_instruction_t& data) override
        {
            if (data.damage.empty())
            {
                return;
            }

            if (!self->first_frame)
            {
                self->first_frame = clock_t::now();
            }

            const auto box = self->get_bounding_box();
            const auto a = self->opacity;
            auto backdrop = data.damage;
            if (self->logo)
            {
                const auto tile = self->spinner_box();
                // Composite the opaque logo tile and backdrop at the same opacity without overlap.
                backdrop ^= (backdrop & tile);
                data.pass->add_texture(self->logo, data.target, tile, data.damage, a);
            }

            data.pass->add_rect({RED * a, GREEN * a, BLUE * a, a}, data.target, box, backdrop);
        }
    };

  public:
    float opacity = 1;
    std::optional<clock_t::time_point> first_frame;

    wf::geometry_t spinner_box()
    {
        const auto box = get_bounding_box();
        const auto size = std::floor(std::min({160.0, box.width / 3, box.height / 3}));
        return {std::floor(box.x + (box.width - size) / 2),
            std::floor(box.y + (box.height - size) / 2), size, size};
    }

    void advance(double elapsed, double reveal)
    {
        const auto intro = ease(elapsed / INTRO_MS);
        opacity = 1 - reveal;
        logo = spinner.draw(elapsed, intro * opacity, intro * opacity);
    }

    explicit splash_node_t(wf::output_t *output) : node_t(false), output(output)
    {}

    wf::geometry_t get_bounding_box() override
    {
        return output->get_layout_geometry();
    }

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& out,
        wf::scene::damage_callback push_damage, wf::output_t *shown_on) override
    {
        if (shown_on == output)
        {
            out.push_back(std::make_unique<instance_t>(this, push_damage, shown_on));
        }
    }
};

class splash_t : public wf::per_output_plugin_instance_t
{
    std::shared_ptr<splash_node_t> splash;
    wf::wl_timer<true> animation_tick;
    clock_t::time_point deadline;
    std::optional<clock_t::time_point> reveal_start;
    bool ready = false;

    void clear()
    {
        if (splash)
        {
            wf::scene::remove_child(splash);
            splash.reset();
            output->render->damage_whole();
        }
    }

    bool animate()
    {
        const auto now = clock_t::now();
        using ms = std::chrono::duration<double, std::milli>;
        if (!splash->first_frame)
        {
            if (now >= deadline)
            {
                on_mapped.disconnect();
                clear();
                return false;
            }

            return true;
        }

        const double elapsed = ms(now - *splash->first_frame).count();
        // Fast startups still get a complete entrance and a beat of spinning.
        if (!reveal_start && ((ready && elapsed >= MIN_VISIBLE_MS) || now >= deadline))
        {
            on_mapped.disconnect();
            reveal_start = now;
        }

        const double reveal = reveal_start ? ms(now - *reveal_start).count() / REVEAL_MS : 0;
        if (reveal >= 1)
        {
            clear();
            return false;
        }

        splash->advance(elapsed, ease(reveal));
        if (reveal_start)
        {
            output->render->damage_whole();
        } else
        {
            wf::scene::damage_node(splash, splash->spinner_box());
        }

        return true;
    }

    void check_ready()
    {
        bool desktop = false, taskbar = false;
        for (auto view : wf::get_core().get_all_views())
        {
            if (!view->is_mapped() || view->get_output() != output ||
                view->role != wf::VIEW_ROLE_DESKTOP_ENVIRONMENT)
            {
                continue;
            }

            auto surface = view->get_wlr_surface();
            if (auto layer = surface ? wlr_layer_surface_v1_try_from_wlr_surface(surface) : nullptr)
            {
                const std::string_view name = layer->namespace_t ? layer->namespace_t : "";
                desktop |= name == "wfde-desktop";
                taskbar |= name == "wfde-taskbar";
            }
        }

        ready = desktop && taskbar;
    }

    wf::signal::connection_t<wf::view_mapped_signal> on_mapped = [this] (auto *ev)
    {
        if (ev->view->role == wf::VIEW_ROLE_DESKTOP_ENVIRONMENT)
        {
            check_ready();
        }
    };

  public:
    void init() override
    {
        // Hotplug and plugin reload are not session startup.
        if (wf::get_core().get_current_state() != wf::compositor_state_t::START_PLUGINS)
        {
            return;
        }

        splash = std::make_shared<splash_node_t>(output);
        wf::scene::add_front(wf::get_core().scene()->layers[int(wf::scene::layer::OVERLAY)], splash);
        output->render->damage_whole();
        output->connect(&on_mapped);
        deadline = clock_t::now() + std::chrono::seconds(5);
        animation_tick.set_timeout(16, [this] { return animate(); });
        check_ready();
    }

    void fini() override
    {
        on_mapped.disconnect();
        animation_tick.disconnect();
        clear();
    }
};
}

DECLARE_WAYFIRE_PLUGIN(wf::per_output_plugin_t<splash_t>);
