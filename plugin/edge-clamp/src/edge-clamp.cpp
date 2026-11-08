/*
 * edge-clamp: keep the pointer a little further inside the right and bottom
 * edges of the screen.
 *
 * wlroots stops the pointer 1/256 px before the right and bottom edge of the
 * output layout. Chromium (and so every Electron app) treats a pointer that
 * close to its window's edge as outside of the window: on a maximized window
 * the close button and the scrollbar don't react on the last pixel column.
 *
 * This plugin stops the pointer 1/64 px before those edges instead. That is
 * still on the last physical pixel at any scale, and far enough for Chromium.
 * Edges with another output next to them are left alone.
 */

#include <cmath>

#include <wayfire/core.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/signal-provider.hpp>

extern "C" {
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/util/box.h>
}

namespace
{
constexpr double EDGE_MARGIN = 1.0 / 64;

/**
 * Where the pointer ends up when it is moved to @p: the closest point in the
 * output layout (like wlroots), but at least EDGE_MARGIN inside a right or
 * bottom edge which has no output beyond it.
 */
wf::pointf_t clamp_to_layout(wf::pointf_t p)
{
    auto layout = wf::get_core().output_layout->get_handle();
    double x, y;
    wlr_output_layout_closest_point(layout, nullptr, p.x, p.y, &x, &y);
    if (std::isnan(x) || std::isnan(y))
    {
        return p;
    }

    wlr_output *output = wlr_output_layout_output_at(layout, x, y);
    if (!output)
    {
        return {x, y};
    }

    wlr_box box;
    wlr_output_layout_get_box(layout, output, &box);
    const double right  = box.x + box.width;
    const double bottom = box.y + box.height;
    if ((x > right - EDGE_MARGIN) && !wlr_output_layout_output_at(layout, right, y))
    {
        x = right - EDGE_MARGIN;
    }

    if ((y > bottom - EDGE_MARGIN) && !wlr_output_layout_output_at(layout, x, bottom))
    {
        y = bottom - EDGE_MARGIN;
    }

    return {x, y};
}
}

class wayfire_edge_clamp : public wf::plugin_interface_t
{
    /* Relative motion (mice, touchpads): shorten the delta. Runs before the
     * cursor is moved and the motion is sent to clients. Relative-pointer
     * clients (games) still get the full, unaccelerated delta. */
    wf::signal::connection_t<wf::input_event_signal<wlr_pointer_motion_event>> on_motion =
        [=] (wf::input_event_signal<wlr_pointer_motion_event> *ev)
    {
        auto cursor = wf::get_core().get_cursor_position();
        wf::pointf_t target{cursor.x + ev->event->delta_x, cursor.y + ev->event->delta_y};
        auto clamped = clamp_to_layout(target);
        if (clamped.x != target.x)
        {
            ev->event->delta_x = clamped.x - cursor.x;
        }

        if (clamped.y != target.y)
        {
            ev->event->delta_y = clamped.y - cursor.y;
        }
    };

    /* Absolute motion (VMs, some touch/pen devices in pointer mode): move the
     * normalized position. Assumes the device spans the whole layout, which is
     * how Wayfire maps it unless configured otherwise. */
    wf::signal::connection_t<wf::input_event_signal<wlr_pointer_motion_absolute_event>> on_motion_absolute =
        [=] (wf::input_event_signal<wlr_pointer_motion_absolute_event> *ev)
    {
        wlr_box box;
        wlr_output_layout_get_box(wf::get_core().output_layout->get_handle(), nullptr, &box);
        if (wlr_box_empty(&box))
        {
            return;
        }

        wf::pointf_t target{box.x + ev->event->x * box.width, box.y + ev->event->y * box.height};
        auto clamped = clamp_to_layout(target);
        if (clamped.x != target.x)
        {
            ev->event->x = (clamped.x - box.x) / box.width;
        }

        if (clamped.y != target.y)
        {
            ev->event->y = (clamped.y - box.y) / box.height;
        }
    };

  public:
    void init() override
    {
        wf::get_core().connect(&on_motion);
        wf::get_core().connect(&on_motion_absolute);
    }

    void fini() override
    {
        on_motion.disconnect();
        on_motion_absolute.disconnect();
    }

    bool is_unloadable() override
    {
        return true;
    }
};

DECLARE_WAYFIRE_PLUGIN(wayfire_edge_clamp);
