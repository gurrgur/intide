#pragma once

#include <memory>
#include <wayfire/object.hpp>
#include <wayfire/toplevel.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/signal-definitions.hpp>

namespace windeco
{
class back_node_t;
class front_node_t;

/** Decorator attached as custom data to a decorated toplevel. */
class decorator_t : public wf::custom_data_t
{
    wayfire_toplevel_view view;
    bool outline;
    std::shared_ptr<back_node_t> back;
    std::shared_ptr<front_node_t> front;

    wf::signal::connection_t<wf::view_activated_state_signal> on_activated;
    wf::signal::connection_t<wf::view_geometry_changed_signal> on_geometry_changed;
    wf::signal::connection_t<wf::view_fullscreen_signal> on_fullscreen;
    wf::signal::connection_t<wf::view_tiled_signal> on_tiled;
    wf::signal::connection_t<wf::view_title_changed_signal> on_title_changed;
    wf::signal::connection_t<wf::view_app_id_changed_signal> on_app_id_changed;
    wf::signal::connection_t<wf::view_set_output_signal> on_set_output;

  public:
    /** @param outline Only the outline, rounded corners and shadow, for client-side decorated windows. */
    decorator_t(wayfire_toplevel_view view, bool outline);
    ~decorator_t();

    wf::decoration_margins_t get_margins(const wf::toplevel_state_t& state);

    bool is_outline() const
    {
        return outline;
    }

    /** The style changed: drop caches and repaint. */
    void style_changed();
};
}
