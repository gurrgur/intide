#pragma once

// Click-to-pick a window, for Settings (e.g. choosing outline-only apps).
// Input is grabbed on every output and shown with a crosshair; the next left
// click reports the window under the pointer, any other button or Escape cancels.
// The click itself never reaches the window.

#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/scene-input.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/view.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/plugins/common/input-grab.hpp>
#include <linux/input-event-codes.h>

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace wfde
{
struct picked_view
{
    bool cancelled = true;
    uint32_t id = 0;
    std::string app_id, title;
};

class view_picker : public wf::pointer_interaction_t, public wf::keyboard_interaction_t,
    public wf::touch_interaction_t
{
    struct output_grab
    {
        std::unique_ptr<wf::input_grab_t> grab;
    };

    std::map<wf::output_t*, output_grab> grabs;
    std::function<void(const picked_view&)> on_done;
    bool pressed = false;
    wf::plugin_activation_data_t activation{
        .name = "wfde-view-picker",
        .capabilities = wf::CAPABILITY_GRAB_INPUT,
    };

    wf::signal::connection_t<wf::output_removed_signal> on_output_removed = [this] (wf::output_removed_signal *ev)
    {
        if (grabs.count(ev->output)) finish(false);
    };

    void release_grabs()
    {
        for (auto& [output, g] : grabs)
        {
            g.grab->ungrab_input();
            output->deactivate_plugin(&activation);
        }

        grabs.clear();
        on_output_removed.disconnect();
    }

    void finish(bool pick)
    {
        if (!active()) return;
        auto done = std::move(on_done);
        on_done = nullptr;
        pressed = false;
        // Ungrab first, so the lookup finds the window instead of our grab node.
        release_grabs();
        wf::get_core().set_cursor("default");
        picked_view result;
        if (pick)
        {
            auto cursor = wf::get_core().get_cursor_position();
            if (auto hit = wf::get_core().scene()->find_node_at(cursor))
            {
                auto view = wf::toplevel_cast(wf::node_to_view(hit->node.get()));
                if (view)
                {
                    result.cancelled = false;
                    result.id = view->get_id();
                    result.app_id = view->get_app_id();
                    result.title = view->get_title();
                }
            }
        }

        if (done) done(result);
    }

  public:
    bool active() const
    {
        return (bool)on_done;
    }

    /** Throws if another plugin holds an exclusive grab on some output. */
    void start(std::function<void(const picked_view&)> done)
    {
        if (active()) throw std::runtime_error("A window pick is already in progress");
        for (auto output : wf::get_core().output_layout->get_outputs())
        {
            if (!output->activate_plugin(&activation))
            {
                release_grabs();
                throw std::runtime_error("Another action is in progress; try again");
            }

            auto& g = grabs[output];
            g.grab = std::make_unique<wf::input_grab_t>("wfde-view-picker", output, this, this, this);
            g.grab->grab_input(wf::scene::layer::DWIDGET);
        }

        if (grabs.empty()) throw std::runtime_error("No display available");
        on_done = std::move(done);
        wf::get_core().output_layout->connect(&on_output_removed);
        wf::get_core().set_cursor("crosshair");
    }

    void cancel()
    {
        finish(false);
    }

    void handle_pointer_enter(wf::pointf_t) override
    {
        wf::get_core().set_cursor("crosshair");
    }

    void handle_pointer_motion(wf::pointf_t, uint32_t) override
    {
        wf::get_core().set_cursor("crosshair");
    }

    // Act on release, so the release does not reach the window under the pointer.
    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        if (ev.state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            pressed = true;
            return;
        }

        if (pressed) finish(ev.button == BTN_LEFT);
    }

    void handle_touch_down(uint32_t, int finger_id, wf::pointf_t) override
    {
        if (finger_id == 0) pressed = true;
    }

    void handle_touch_up(uint32_t, int finger_id, wf::pointf_t lift_off) override
    {
        if (finger_id != 0 || !pressed) return;
        wf::get_core().warp_cursor(lift_off);
        finish(true);
    }

    void handle_keyboard_key(wf::seat_t*, wlr_keyboard_key_event ev) override
    {
        if (ev.state == WL_KEYBOARD_KEY_STATE_PRESSED && ev.keycode == KEY_ESC) finish(false);
    }
};
}
