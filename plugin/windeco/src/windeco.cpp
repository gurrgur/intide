#include <cmath>
#include <string>

#include <wayfire/plugin.hpp>
#include <wayfire/core.hpp>
#include <wayfire/view.hpp>
#include <wayfire/toplevel.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/matcher.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/workarea.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/txn/transaction-manager.hpp>
#include <wayfire/util.hpp>

#include "deco-node.hpp"
#include "style.hpp"
#include "icons.hpp"
#include "../../common/text-warmup.hpp"

namespace
{
void restyle_all_views()
{
    for (auto& view : wf::get_core().get_all_views())
    {
        if (auto toplevel = wf::toplevel_cast(view))
        {
            if (auto deco = toplevel->toplevel()->get_data<windeco::decorator_t>())
            {
                deco->style_changed();
                /* Title bar height etc. may have changed: recompute margins. */
                wf::get_core().tx_manager->schedule_object(toplevel->toplevel());
            }
        }
    }
}
}

class wayfire_windeco : public wf::plugin_interface_t
{
    wf::view_matcher_t ignore_views{"windeco/ignore_views"};
    wf::view_matcher_t forced_views{"windeco/forced_views"};
    wf::view_matcher_t outline_views{"windeco/outline_views"};

    /* The matchers update themselves when their option changes; re-check all
     * views afterwards. */
    wf::option_wrapper_t<std::string> ignore_option{"windeco/ignore_views"};
    wf::option_wrapper_t<std::string> forced_option{"windeco/forced_views"};
    wf::option_wrapper_t<std::string> outline_option{"windeco/outline_views"};
    wf::wl_idle_call idle_update_all;
    std::function<void()> on_rules_changed = [=] ()
    {
        idle_update_all.run_once([=] ()
        {
            for (auto& view : wf::get_core().get_all_views())
            {
                update_view_decoration(view);
            }
        });
    };

    enum class deco_mode_t
    {
        NONE,
        FULL,
        OUTLINE,
    };

    wf::signal::connection_t<wf::txn::new_transaction_signal> on_new_tx =
        [=] (wf::txn::new_transaction_signal *ev)
    {
        for (const auto& obj : ev->tx->get_objects())
        {
            auto toplevel = std::dynamic_pointer_cast<wf::toplevel_t>(obj);
            if (!toplevel)
            {
                continue;
            }

            if (auto deco = toplevel->get_data<windeco::decorator_t>())
            {
                /* Keep the client area in place when margins change. */
                auto& pending = toplevel->pending();
                pending.margins = deco->get_margins(pending);
                continue;
            }

            if (toplevel->current().mapped || !toplevel->pending().mapped)
            {
                continue;
            }

            auto view = wf::find_view_for_toplevel(toplevel);
            wf::dassert(view != nullptr, "Mapping a toplevel means there must be a corresponding view!");
            auto mode = wanted_mode(view);
            if (mode != deco_mode_t::NONE)
            {
                adjust_new_decorations(view, mode == deco_mode_t::OUTLINE);
            }
        }
    };

    wf::signal::connection_t<wf::view_decoration_state_updated_signal> on_decoration_state_changed =
        [=] (wf::view_decoration_state_updated_signal *ev)
    {
        update_view_decoration(ev->view);
    };

    wf::signal::connection_t<wf::view_tiled_signal> on_view_tiled = [=] (wf::view_tiled_signal *ev)
    {
        update_view_decoration(ev->view);
    };

    /* A new output scale changes the margins and all pixel sizes. */
    wf::signal::connection_t<wf::output_configuration_changed_signal> on_output_config =
        [=] (wf::output_configuration_changed_signal *ev)
    {
        if (ev->changed_fields & (wf::OUTPUT_SCALE_CHANGE | wf::OUTPUT_TRANSFORM_CHANGE))
        {
            restyle_all_views();
        }
    };

    wf::signal::connection_t<wf::output_added_signal> on_output_added = [=] (wf::output_added_signal *ev)
    {
        ev->output->connect(&on_output_config);
    };

  public:
    void init() override
    {
        windeco::style_init();
        windeco::icon_jobs_start();
        wfde::warm_up_text(windeco::current_style().font + " " +
            std::to_string((int)std::lround(windeco::current_style().font_px)) + "px");
        windeco::style_set_changed_callback(&restyle_all_views);

        wf::get_core().connect(&on_decoration_state_changed);
        wf::get_core().tx_manager->connect(&on_new_tx);
        wf::get_core().connect(&on_view_tiled);
        wf::get_core().output_layout->connect(&on_output_added);
        for (auto output : wf::get_core().output_layout->get_outputs())
        {
            output->connect(&on_output_config);
        }

        ignore_option.set_callback(on_rules_changed);
        forced_option.set_callback(on_rules_changed);
        outline_option.set_callback(on_rules_changed);

        for (auto& view : wf::get_core().get_all_views())
        {
            update_view_decoration(view);
        }
    }

    void fini() override
    {
        for (auto view : wf::get_core().get_all_views())
        {
            if (auto toplevel = wf::toplevel_cast(view))
            {
                if (toplevel->toplevel()->has_data<windeco::decorator_t>())
                {
                    remove_decoration(toplevel);
                    wf::get_core().tx_manager->schedule_object(toplevel->toplevel());
                }
            }
        }

        windeco::style_fini();
        windeco::icon_jobs_stop();
        windeco::clear_icon_cache();
    }

    /** Full decorations for windows which want them, the outline only for listed client-side decorated
     * windows. */
    deco_mode_t wanted_mode(wayfire_toplevel_view view)
    {
        if (ignore_views.matches(view))
        {
            return deco_mode_t::NONE;
        }

        if (forced_views.matches(view) || view->should_be_decorated())
        {
            return deco_mode_t::FULL;
        }

        return outline_views.matches(view) ? deco_mode_t::OUTLINE : deco_mode_t::NONE;
    }

    deco_mode_t current_mode(wayfire_toplevel_view view)
    {
        auto deco = view->toplevel()->get_data<windeco::decorator_t>();
        if (!deco)
        {
            return deco_mode_t::NONE;
        }

        return deco->is_outline() ? deco_mode_t::OUTLINE : deco_mode_t::FULL;
    }

    void adjust_new_decorations(wayfire_toplevel_view view, bool outline)
    {
        auto toplevel = view->toplevel();
        toplevel->store_data(std::make_unique<windeco::decorator_t>(view, outline));
        auto deco     = toplevel->get_data<windeco::decorator_t>();
        auto& pending = toplevel->pending();
        pending.margins = deco->get_margins(pending);

        if (!pending.fullscreen && !pending.tiled_edges)
        {
            pending.geometry = wf::expand_geometry_by_margins(pending.geometry, pending.margins);
            if (view->get_output())
            {
                pending.geometry = wf::clamp(pending.geometry, view->get_output()->workarea->get_workarea());
            }
        }
    }

    void remove_decoration(wayfire_toplevel_view view)
    {
        view->toplevel()->erase_data<windeco::decorator_t>();
        auto& pending = view->toplevel()->pending();
        if (!pending.fullscreen && !pending.tiled_edges)
        {
            pending.geometry = wf::shrink_geometry_by_margins(pending.geometry, pending.margins);
        }

        pending.margins = {0, 0, 0, 0};
    }

    void update_view_decoration(wayfire_view view)
    {
        if (auto toplevel = wf::toplevel_cast(view))
        {
            const auto wants = wanted_mode(toplevel);
            const auto has   = current_mode(toplevel);
            if (wants != has)
            {
                if (has != deco_mode_t::NONE)
                {
                    remove_decoration(toplevel);
                }

                if (wants != deco_mode_t::NONE)
                {
                    adjust_new_decorations(toplevel, wants == deco_mode_t::OUTLINE);
                }

                wf::get_core().tx_manager->schedule_object(toplevel->toplevel());
            }
        }
    }
};

DECLARE_WAYFIRE_PLUGIN(wayfire_windeco);
