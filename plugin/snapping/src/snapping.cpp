// WFDE's move controller. Shared drag/output handling stays in Wayfire; grid owns tiling.
#include "geometry.hpp"
#include <wayfire/per-output-plugin.hpp>
#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/scene-input.hpp>
#include <wayfire/view-helpers.hpp>
#include <wayfire/plugins/common/util.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/workarea.hpp>
#include <wayfire/workspace-set.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/plugins/common/input-grab.hpp>
#include <wayfire/plugins/common/move-drag-interface.hpp>
#include <wayfire/plugins/common/preview-indication.hpp>
#include <wayfire/plugins/common/shared-core-data.hpp>
#include <wayfire/plugins/grid.hpp>
#include <wayfire/touch/touch.hpp>
#include <wayfire/util.hpp>
#include <cmath>
#include <sstream>
#include <wayfire/util/log.hpp>

class wfde_snapping : public wf::per_output_plugin_instance_t,
    public wf::pointer_interaction_t, public wf::touch_interaction_t
{
    wf::option_wrapper_t<wf::buttonbinding_t> activate{"snapping/activate"};
    wf::option_wrapper_t<bool> enable_snap{"snapping/enable_snap"};
    wf::option_wrapper_t<bool> enable_snap_off{"snapping/enable_snap_off"};
    wf::option_wrapper_t<int> threshold{"snapping/snap_threshold"};
    wf::option_wrapper_t<int> corner_threshold{"snapping/quarter_snap_threshold"};
    wf::option_wrapper_t<int> restore_threshold{"snapping/snap_off_threshold"};
    wf::shared_data::ref_ptr_t<wf::move_drag::core_drag_t> drag;
    std::unique_ptr<wf::input_grab_t> input;
    wf::plugin_activation_data_t activation = {
        .name = "snapping",
        .capabilities = wf::CAPABILITY_GRAB_INPUT | wf::CAPABILITY_MANAGE_DESKTOP,
    };
    wf::button_callback binding;
    wf::pointf_t press{}, last_press{}, release_position{};
    wfde::snapping::point anchor{};
    wayfire_toplevel_view waiting;
    bool restoring = false, released = false;
    wf::wl_idle_call restore_ready;
    wf::wl_timer<true> restore_watch;
    int slot = 0;
    std::shared_ptr<wf::preview_indication_t> preview;

    wf::pointf_t position()
    {
        if (wf::get_core().get_touch_state().fingers.empty())
            return wf::get_core().get_cursor_position();
        auto p = wf::get_core().get_touch_state().get_center().current;
        return {p.x, p.y};
    }

    bool stock_move_configured()
    {
        std::istringstream plugins(wf::option_wrapper_t<std::string>{"core/plugins"}.value());
        for (std::string name; plugins >> name;) if (name == "move") return true;
        return false;
    }

    bool can_move(wayfire_toplevel_view view)
    {
        return !stock_move_configured() && view && view->is_mapped() &&
            (view->get_allowed_actions() & wf::VIEW_ALLOW_MOVE) &&
            view->role != wf::VIEW_ROLE_DESKTOP_ENVIRONMENT &&
            output->can_activate_plugin(&activation, wf::PLUGIN_ACTIVATE_ALLOW_MULTIPLE);
    }

    bool grab()
    {
        if (!output->activate_plugin(&activation)) return false;
        input->grab_input(wf::scene::layer::OVERLAY);
        return true;
    }

    void clear_preview()
    {
        if (preview)
        {
            preview->set_target_geometry(position() - wf::origin(output->get_layout_geometry()), 0, true);
            preview.reset();
        }
        slot = 0;
    }

    void update_preview(wf::pointf_t global)
    {
        auto p = global - wf::origin(output->get_layout_geometry());
        int next = 0;
        if (enable_snap && drag->view && !drag->view->pending_fullscreen() &&
            (output->get_relative_geometry() & wf::point_t{int(p.x), int(p.y)}))
            next = wfde::snapping::edge_slot(output->workarea->get_workarea(), p,
                threshold, corner_threshold);
        if (next == slot) return;
        clear_preview();
        slot = next;
        if (slot)
        {
            preview = std::make_shared<wf::preview_indication_t>(p, output, "snapping");
            preview->set_target_geometry(wf::grid::get_slot_dimensions(output, slot), 1);
        }
    }

    void deactivate()
    {
        clear_preview();
        restore_ready.disconnect();
        restore_watch.disconnect();
        on_unmap.disconnect();
        if (waiting)
        {
            waiting->erase_property("wfde-snapping-restore");
            wf::get_core().default_wm->set_view_grabbed(waiting, false);
        }
        waiting = nullptr;
        restoring = released = false;
        input->ungrab_input();
        output->deactivate_plugin(&activation);
    }

    void start(wayfire_toplevel_view view, bool restored, wf::pointf_t target)
    {
        wf::move_drag::drag_options_t options;
        options.enable_snap_off = false;
        if (restored)
        {
            auto frame = view->get_geometry();
            auto bounds = wf::view_bounding_box_up_to(view, "wobbly");
            auto relative = wfde::snapping::render_anchor(frame, bounds, anchor);
            drag->set_pending_drag(target);
            drag->start_drag(view, {relative.x, relative.y}, options);
        } else
        {
            drag->set_pending_drag(press);
            drag->start_drag(view, options);
        }
        drag->handle_motion(target);
    }

    void finish_restore()
    {
        if (!waiting || !restoring || !waiting->is_mapped() || waiting->toplevel()->current().tiled_edges)
            return;
        auto view = waiting;
        view->erase_property("wfde-snapping-restore");
        bool drop = released;
        waiting = nullptr;
        on_unmap.disconnect();
        restore_watch.disconnect();
        restoring = released = false;
        start(view, true, drop ? release_position : position());
        if (drop) drag->handle_input_released();
    }

    wf::signal::connection_t<wf::view_pre_unmap_signal> on_unmap = [=] (auto) { deactivate(); };

    void motion()
    {
        if (waiting)
        {
            if (!restoring && std::hypot(position().x - press.x, position().y - press.y) >=
                double(restore_threshold))
            {
                restoring = true;
                waiting->set_property("wfde-snapping-restore", true);
                wf::get_core().default_wm->tile_request(waiting, 0);
                // Coalescing can destroy transactions without applied signals; watch state only while restoring.
                restore_watch.set_timeout(16, [=] ()
                {
                    if (!waiting->toplevel()->current().tiled_edges)
                        // Let decoration nodes consume the applied margins before measuring the frame.
                        restore_ready.run_once([=] { finish_restore(); });
                    return true;
                });
            }
            return;
        }
        if (drag->view)
        {
            drag->handle_motion(position());
        }
    }

    void release()
    {
        if (waiting)
        {
            if (released) return;
            if (restoring)
            {
                released = true;
                release_position = position(); // Drop at release, not at the pointer's later location.
            } else deactivate();
        } else if (drag->view) drag->handle_input_released();
    }

    void initiate(wayfire_toplevel_view view, wf::pointf_t origin)
    {
        if (waiting || drag->view || !can_move(view) || !grab()) return;
        press = origin;
        if (enable_snap_off && view->pending_tiled_edges() && !view->pending_fullscreen())
        {
            auto frame = view->get_geometry();
            auto local = press - wf::origin(view->get_output()->get_layout_geometry());
            anchor = wfde::snapping::frame_anchor(frame, local);
            waiting = view;
            view->connect(&on_unmap);
            wf::get_core().default_wm->set_view_grabbed(view, true);
            motion();
        } else start(view, false, position());
    }

    wf::signal::connection_t<wf::input_event_signal<wlr_pointer_button_event>> on_press = [=] (auto ev)
    {
        if (ev->event->state == WL_POINTER_BUTTON_STATE_PRESSED) last_press = position();
    };
    wf::signal::connection_t<wf::post_input_event_signal<wlr_touch_down_event>> on_touch = [=] (auto ev)
    {
        if (!ev->event->touch_id) last_press = position();
    };
    wf::signal::connection_t<wf::view_move_request_signal> on_move = [=] (auto ev)
    {
        initiate(ev->view, last_press);
    };
    wf::signal::connection_t<wf::move_drag::drag_focus_output_signal> on_focus = [=] (auto ev)
    {
        if (ev->focus_output == output && can_move(drag->view))
        {
            drag->set_scale(1.0);
            if (!output->is_plugin_active(activation.name)) grab();
            else input->regrab_input();
        } else clear_preview();
    };
    wf::signal::connection_t<wf::move_drag::drag_motion_signal> on_motion = [=] (auto ev)
    {
        if (drag->current_output == output) update_preview(ev->current_position);
    };
    wf::signal::connection_t<wf::move_drag::drag_done_signal> on_done = [=] (auto ev)
    {
        if (ev->focused_output == output && can_move(ev->main_view))
        {
            auto& wm = wf::get_core().default_wm;
            wm->update_last_windowed_geometry(ev->main_view);
            wm->set_view_grabbed(ev->main_view, true);
            wf::move_drag::adjust_view_on_output(ev);
            if (enable_snap && slot && !ev->main_view->pending_fullscreen())
                wm->tile_request(ev->main_view, wf::grid::get_tiled_edges_for_slot(slot));
            wm->set_view_grabbed(ev->main_view, false);
            wf::view_change_workspace_signal changed;
            changed.view = ev->main_view;
            changed.to = output->wset()->get_current_workspace();
            changed.old_workspace_valid = false;
            output->emit(&changed);
        }
        deactivate();
    };

  public:
    void init() override
    {
        if (stock_move_configured())
        {
            LOGE("snapping: remove stock move from core/plugins; refusing duplicate move controllers");
            return;
        }
        input = std::make_unique<wf::input_grab_t>("snapping", output, nullptr, this, this);
        input->set_wants_raw_input(true);
#ifdef WF_HAS_POINTER_TOUCH_GRAB
        input->set_preserves_keyboard_focus(true);
#endif
        activation.cancel = [=] { if (waiting) deactivate(); else release(); };
        binding = [=] (auto)
        {
            initiate(wf::toplevel_cast(wf::get_core().get_cursor_focus_view()), position());
            return false;
        };
        output->add_button(activate, &binding);
        output->connect(&on_move);
        wf::get_core().connect(&on_press);
        wf::get_core().connect(&on_touch);
        drag->connect(&on_focus);
        drag->connect(&on_motion);
        drag->connect(&on_done);
    }
    void handle_pointer_motion(wf::pointf_t, uint32_t) override { motion(); }
    void handle_pointer_button(const wlr_pointer_button_event& event) override
    {
        if (event.state == WL_POINTER_BUTTON_STATE_RELEASED) release();
    }
    void handle_touch_motion(uint32_t, int, wf::pointf_t) override { motion(); }
    void handle_touch_up(uint32_t, int, wf::pointf_t) override
    {
        if (wf::get_core().get_touch_state().fingers.empty()) release();
    }
    void fini() override
    {
        if (!input) return;
        if (input->is_grabbed() && drag->view) drag->handle_input_released();
        deactivate();
        output->rem_binding(&binding);
    }
};
// Only loader entry points are public; do not interpose expo's copy of the drag helper.
#pragma GCC visibility push(default)
DECLARE_WAYFIRE_PLUGIN(wf::per_output_plugin_t<wfde_snapping>);
#pragma GCC visibility pop
