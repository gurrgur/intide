#pragma once

/*
 * Restored windows keep the size they are restored to.
 *
 * Chromium (Chrome, Electron apps) turns a configured size into its window bounds with the
 * decoration insets of the state it is leaving. When the compositor restores a maximized or
 * tiled window (grid, snapping, keyboard), the configure clears the tiled state and sets the
 * restore size at once: Chromium adds the tiled insets (none) and then draws its normal
 * frame, whose invisible resize border (10 px per side) comes out of that size. Each
 * restore made the window 20 px narrower and lower. Restores Chromium starts itself (its
 * own button) switch its frame first and are not affected.
 *
 * When a restore is applied and an xdg-shell client has committed a different size than
 * the configure it acked, configure that size once more; by then the client knows its
 * insets. The next commit is no longer a restore, so a client that keeps its own size
 * (e.g. a terminal snapping to its cell grid) gets exactly one extra configure.
 */

#include <wayfire/core.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/toplevel.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/txn/transaction-manager.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>

namespace wfde
{
class restore_size_t
{
    wf::signal::connection_t<wf::view_tiled_signal> on_tiled = [] (wf::view_tiled_signal *ev)
    {
        auto view = ev->view;
        if (!view || !ev->old_edges || ev->new_edges || !view->is_mapped() ||
            view->pending_tiled_edges() || view->pending_fullscreen())
        {
            return;
        }

        auto surface = view->get_wlr_surface();
        auto *xdg    = surface ? wlr_xdg_toplevel_try_from_wlr_surface(surface) : nullptr;
        if (!xdg || !xdg->base->initialized)
        {
            return;
        }

        const int width  = xdg->current.width;
        const int height = xdg->current.height;
        const auto& actual = xdg->base->geometry;
        if ((width <= 0) || (height <= 0) || ((actual.width == width) && (actual.height == height)))
        {
            return;
        }

        auto toplevel = view->toplevel();
        auto& pending = toplevel->pending();
        if (pending.geometry != toplevel->current().geometry)
        {
            return; // someone already moved on (a drag, another request)
        }

        pending.geometry.width  = width + pending.margins.left + pending.margins.right;
        pending.geometry.height = height + pending.margins.top + pending.margins.bottom;
        wf::get_core().tx_manager->schedule_object(toplevel);
    };

  public:
    restore_size_t()
    {
        wf::get_core().connect(&on_tiled);
    }
};
}
