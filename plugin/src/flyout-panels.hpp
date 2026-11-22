#pragma once

/*
 * Shell flyouts bring the taskbar over fullscreen windows, like Windows.
 *
 * Wayfire hides the TOP layer while a fullscreen window is on top of an output's stack
 * (promotion-manager.hpp). The taskbar and the flyouts (start menu, quick settings, ...)
 * are layer surfaces on that layer, so Super over a fullscreen game or video opened an
 * invisible start menu that still took the keyboard. While any wfde flyout is mapped on
 * an output, enable that output's TOP layer as well. Node enabling is counted, so this
 * pairs up with whatever the promotion manager (or the overview) does meanwhile: once
 * the last flyout unmaps, the layer goes back to the state Wayfire wants.
 */

#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/view.hpp>
#include <wayfire/view-helpers.hpp>

#include <map>
#include <string>

namespace wfde
{
class flyout_panels_t
{
    /* Mapped flyouts and the output whose TOP layer each one holds enabled. */
    std::map<wf::view_interface_t*, wf::output_t*> flyouts;
    std::map<wf::output_t*, int> count;

    static bool is_flyout(wayfire_view view)
    {
        if (!view || (view->role != wf::VIEW_ROLE_DESKTOP_ENVIRONMENT) || !view->get_output() ||
            (wf::get_view_layer(view) != wf::scene::layer::TOP))
        {
            return false;
        }

        // Layer surfaces report their namespace as the app id. The taskbar is what gets
        // shown, not a reason to show it.
        const std::string ns = view->get_app_id();
        return (ns.rfind("wfde-", 0) == 0) && (ns != "wfde-taskbar");
    }

    void hold(wf::output_t *output, bool on)
    {
        int& n = count[output];
        n += on ? 1 : -1;
        if ((on && (n == 1)) || (!on && (n == 0)))
        {
            wf::scene::set_node_enabled(output->node_for_layer(wf::scene::layer::TOP), on);
        }

        if (n == 0)
        {
            count.erase(output);
        }
    }

    void release(wf::view_interface_t *view)
    {
        auto it = flyouts.find(view);
        if (it != flyouts.end())
        {
            auto output = it->second;
            flyouts.erase(it);
            hold(output, false);
        }
    }

    wf::signal::connection_t<wf::view_mapped_signal> on_mapped = [this] (wf::view_mapped_signal *ev)
    {
        if (is_flyout(ev->view) && !flyouts.count(ev->view.get()))
        {
            flyouts[ev->view.get()] = ev->view->get_output();
            hold(ev->view->get_output(), true);
        }
    };

    wf::signal::connection_t<wf::view_unmapped_signal> on_unmapped = [this] (wf::view_unmapped_signal *ev)
    {
        release(ev->view.get());
    };

    /* The output's layers go away with it: forget it without touching them. */
    wf::signal::connection_t<wf::output_pre_remove_signal> on_output_removed =
        [this] (wf::output_pre_remove_signal *ev)
    {
        for (auto it = flyouts.begin(); it != flyouts.end();)
        {
            it = (it->second == ev->output) ? flyouts.erase(it) : std::next(it);
        }

        count.erase(ev->output);
    };

  public:
    flyout_panels_t()
    {
        wf::get_core().connect(&on_mapped);
        wf::get_core().connect(&on_unmapped);
        wf::get_core().output_layout->connect(&on_output_removed);
    }

    ~flyout_panels_t()
    {
        for (auto& [output, n] : count)
        {
            wf::scene::set_node_enabled(output->node_for_layer(wf::scene::layer::TOP), false);
        }
    }
};
}
