#include <algorithm>
#include <chrono>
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

std::shared_ptr<wf::texture_t> make_logo()
{
    auto handle = rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(splash_logo),
        sizeof(splash_logo) - 1, nullptr);
    if (!handle)
    {
        return nullptr;
    }

    constexpr int size = 384;
    auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    auto cr = cairo_create(surface);
    cairo_set_source_rgb(cr, RED, GREEN, BLUE);
    cairo_paint(cr);
    const RsvgRectangle viewport{0, 0, size, size};
    const bool rendered = rsvg_handle_render_document(handle, cr, &viewport, nullptr);
    g_object_unref(handle);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    auto texture = rendered ? wf::owned_texture_t(surface).get_texture() : nullptr;
    cairo_surface_destroy(surface);
    return texture;
}

class splash_node_t : public wf::scene::node_t
{
    wf::output_t *output;
    std::shared_ptr<wf::texture_t> logo = make_logo();

    struct instance_t : wf::scene::simple_render_instance_t<splash_node_t>
    {
        using simple_render_instance_t::simple_render_instance_t;

        void render(const wf::scene::render_instruction_t& data) override
        {
            const auto box = self->get_bounding_box();
            const auto a = self->opacity;
            auto backdrop = data.damage;
            if (self->logo)
            {
                const auto size = std::min({144.0, box.width / 3, box.height / 3});
                const wf::geometry_t tile{box.x + (box.width - size) / 2,
                    box.y + (box.height - size) / 2, size, size};
                // Composite the opaque logo tile and backdrop at the same opacity without overlap.
                backdrop ^= (backdrop & tile);
                data.pass->add_texture(self->logo, data.target, tile, data.damage, a);
            }

            data.pass->add_rect({RED * a, GREEN * a, BLUE * a, a}, data.target, box, backdrop);
        }
    };

  public:
    float opacity = 1;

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
    wf::wl_timer<false> startup_timeout;
    wf::wl_timer<true> fade_tick;

    void clear()
    {
        if (splash)
        {
            wf::scene::remove_child(splash);
            splash.reset();
            output->render->damage_whole();
        }
    }

    void reveal()
    {
        on_mapped.disconnect();
        startup_timeout.disconnect();
        fade_tick.set_timeout(16, [this, start = clock_t::now()] ()
        {
            const auto ms = std::chrono::duration<double, std::milli>(clock_t::now() - start).count();
            if (ms >= 200)
            {
                clear();
                return false;
            }

            splash->opacity = 1 - ms / 200;
            output->render->damage_whole();
            return true;
        });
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

        if (desktop && taskbar)
        {
            reveal();
        }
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
        startup_timeout.set_timeout(5000, [this] { reveal(); });
        check_ready();
    }

    void fini() override
    {
        on_mapped.disconnect();
        startup_timeout.disconnect();
        fade_tick.disconnect();
        clear();
    }
};
}

DECLARE_WAYFIRE_PLUGIN(wf::per_output_plugin_t<splash_t>);
