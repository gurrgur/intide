/*
 * menu-focus: don't let a newly opened window take keyboard focus away from
 * an open panel menu.
 *
 * Whisker Menu (and xfce4-panel itself) use layer-shell surfaces with
 * "on-demand" keyboard interactivity. Wayfire treats those like normal
 * windows for focus: the most recently focused one wins. So when a window
 * maps while the menu is open, Wayfire focuses the new window, the menu gets
 * a focus-out and closes itself.
 *
 * This plugin vetoes the focus request of the new window while such a menu
 * has keyboard focus. The window is still raised. When the menu closes and
 * Wayfire falls back to some other window, the new window gets focus instead.
 * If the user picks a window themselves, that choice is kept.
 */

#include <memory>

#include <wayfire/core.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/signal-provider.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/util.hpp>
#include <wayfire/view-helpers.hpp>
#include <wayfire/view.hpp>
#include <wayfire/window-manager.hpp>

// Includes the layer-shell header when the generated protocol header is found.
#include <wayfire/nonstd/wlroots-full.hpp>

namespace
{
/** The view of the focused node, if it is an on-demand layer surface in the top or overlay layer. */
wayfire_view focused_menu()
{
    auto view = wf::node_to_view(wf::get_core().seat->get_active_node());
    if (!view || !view->is_mapped() || (view->role != wf::VIEW_ROLE_DESKTOP_ENVIRONMENT))
    {
        return nullptr;
    }

    wlr_surface *surface = view->get_wlr_surface();
    auto layer_surface   = surface ? wlr_layer_surface_v1_try_from_wlr_surface(surface) : nullptr;
    if (!layer_surface)
    {
        return nullptr;
    }

    // Exclusive surfaces already win in core, and bottom/background layers aren't menus.
    const auto& state = layer_surface->current;
    if ((state.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND) ||
        (state.layer < ZWLR_LAYER_SHELL_V1_LAYER_TOP))
    {
        return nullptr;
    }

    return view;
}
}

class wayfire_menu_focus : public wf::plugin_interface_t
{
    // The menu which kept focus, and the window which wanted it.
    std::weak_ptr<wf::view_interface_t> menu;
    std::weak_ptr<wf::view_interface_t> pending;
    wf::wl_idle_call idle_focus;

    void forget()
    {
        menu.reset();
        pending.reset();
        idle_focus.disconnect();
    }

    wf::signal::connection_t<wf::view_focus_request_signal> on_focus_request =
        [=] (wf::view_focus_request_signal *ev)
    {
        if (ev->carried_out || !ev->view)
        {
            return;
        }

        auto menu_view = focused_menu();
        if (!menu_view || (menu_view == ev->view))
        {
            return;
        }

        ev->carried_out = true;
        if (ev->view->get_output())
        {
            wf::view_bring_to_front(ev->view);
        }

        menu    = menu_view->weak_from_this();
        pending = ev->view->weak_from_this();
        idle_focus.disconnect();
    };

    wf::signal::connection_t<wf::keyboard_focus_changed_signal> on_focus_changed =
        [=] (wf::keyboard_focus_changed_signal *ev)
    {
        auto menu_view = menu.lock();
        if (!menu_view || pending.expired())
        {
            forget();
            return;
        }

        if (wf::node_to_view(ev->new_focus).get() == menu_view.get())
        {
            return;
        }

        // Only a fallback refocus (menu closed) is ours to override. Clicks,
        // grabs and other plugins choosing a view win.
        if (ev->reason != wf::keyboard_focus_reason::REFOCUS)
        {
            forget();
            return;
        }

        // Don't change focus from inside the seat's focus update.
        idle_focus.run_once([this] ()
        {
            auto view = pending.lock();
            menu.reset();
            pending.reset();
            if (view && view->is_mapped() && view->get_output() && view->get_keyboard_focus_surface())
            {
                wf::get_core().default_wm->focus_raise_view(view.get());
            }
        });
    };

  public:
    void init() override
    {
        wf::get_core().connect(&on_focus_request);
        wf::get_core().connect(&on_focus_changed);
    }

    void fini() override
    {
        on_focus_request.disconnect();
        on_focus_changed.disconnect();
        forget();
    }
};

DECLARE_WAYFIRE_PLUGIN(wayfire_menu_focus);
