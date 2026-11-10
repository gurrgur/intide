/**
 * overview: GNOME Activities / macOS Exposé style window overview for Wayfire.
 *
 * - 3-finger swipe up/down opens/closes the overview: the current workspace
 *   shrinks into a card with rounded corners over the dimmed wallpaper, its
 *   windows spread out side by side, and the neighbouring workspaces peek in.
 * - 3-finger swipe left/right switches workspaces, on the desktop and in the
 *   overview.
 *
 * Swipes follow the fingers and finish like GNOME Shell's swipe tracker: the
 * release velocity is projected forward with friction to decide whether the
 * swipe completes, and the finishing animation starts at the finger speed.
 */
#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <linux/input-event-codes.h>

#include <wayfire/nonstd/wlroots-full.hpp>
#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/per-output-plugin.hpp>
#include <wayfire/render-manager.hpp>
#include <wayfire/scene-input.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/util/duration.hpp>
#include <wayfire/view-helpers.hpp>
#include <wayfire/view-transform.hpp>
#include <wayfire/view.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/workarea.hpp>
#include <wayfire/workspace-set.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/plugins/common/input-grab.hpp>
#include <pango/pangocairo.h>

#include "stage.hpp"

namespace
{
constexpr const char *TRANSFORMER_NAME = "overview";

/* Gesture constants from GNOME Shell's swipe tracker (js/ui/swipeTracker.js). */
constexpr uint32_t VELOCITY_WINDOW_MS = 150;      /* EVENT_HISTORY_THRESHOLD_MS */
constexpr double DRAG_THRESHOLD = 16.0;           /* DRAG_THRESHOLD_DISTANCE */
/* Inside the overview everything is already moving: only enough to tell the axis. */
constexpr double ACTIVE_DRAG_THRESHOLD = 4.0;
constexpr double MIN_RELEASE_MS = 100;            /* MIN_ANIMATION_DURATION */
constexpr double MAX_RELEASE_MS = 400;            /* MAX_ANIMATION_DURATION */
constexpr double DURATION_MULTIPLIER = 3;         /* ease-out-cubic starts at 3x its average speed */
constexpr double ANIMATION_BASE_VELOCITY = 0.002; /* progress per ms */

/* Dragging windows, from GNOME Shell (js/ui/windowPreview.js, js/ui/dnd.js). */
constexpr double DND_THRESHOLD = 8.0;           /* GTK's default drag threshold */
constexpr double DRAG_MAX_SIZE = 256.0;         /* WINDOW_DND_SIZE */
constexpr double DRAG_OPACITY  = 100.0 / 255.0; /* DRAGGING_WINDOW_OPACITY */
constexpr int DRAG_SCALE_MS    = 250;           /* SCALE_ANIMATION_TIME */

double ease_out_cubic(double x)
{
    return 1.0 - std::pow(1.0 - x, 3);
}

double ease_out_quad(double x)
{
    return 1.0 - (1.0 - x) * (1.0 - x);
}

wf::pointf_t center_of(const wf::geometry_t& g)
{
    return {g.x + g.width / 2.0, g.y + g.height / 2.0};
}

wf::geometry_t lerp(const wf::geometry_t& a, const wf::geometry_t& b, double t)
{
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.width + (b.width - a.width) * t,
        a.height + (b.height - a.height) * t,
    };
}

wf::geometry_t offset(wf::geometry_t g, double dx, double dy)
{
    return {g.x + dx, g.y + dy, g.width, g.height};
}

/** Rubber band: w * (1 - e^(-x / w)). Slope 1 at 0, never exceeds w. */
double rubber(double x, double w)
{
    return (w > 0) ? w * (1.0 - std::exp(-x / w)) : 0.0;
}

double rubber_inverse(double y, double w)
{
    return (w > 0) ? -w * std::log(std::max(1e-6, 1.0 - y / w)) : 0.0;
}
}

class wayfire_overview : public wf::per_output_plugin_instance_t,
    public wf::keyboard_interaction_t,
    public wf::pointer_interaction_t,
    public wf::touch_interaction_t
{
    struct entry_t
    {
        std::shared_ptr<wf::scene::view_2d_transformer_t> tr;
        /* Workspace the window belongs to (roots only). */
        wf::point_t ws{0, 0};
        /* Target of the window geometry when fully open, workspace-local (roots only). */
        wf::geometry_t target{0, 0, 0, 0};
        /* Target before the last relayout, to animate between the two. */
        wf::geometry_t prev_target{0, 0, 0, 0};
        bool has_target = false;
        /* Current rectangle of the window geometry, workspace-local (roots only). */
        wf::geometry_t current{0, 0, 0, 0};
        /* We made a minimized view visible and must hide it again. */
        bool was_minimized = false;
    };

    /* Options */
    wf::option_wrapper_t<int> fingers{"overview/fingers"};
    wf::option_wrapper_t<double> swipe_distance{"overview/swipe_distance"};
    wf::option_wrapper_t<double> threshold{"overview/threshold"};
    wf::option_wrapper_t<double> deceleration{"overview/deceleration"};
    wf::option_wrapper_t<double> soft_zone{"overview/soft_zone"};
    wf::option_wrapper_t<double> overshoot{"overview/overshoot"};
    wf::option_wrapper_t<bool> invert{"overview/invert"};
    wf::option_wrapper_t<bool> workspace_swipe{"overview/workspace_swipe"};
    wf::option_wrapper_t<double> workspace_swipe_distance{"overview/workspace_swipe_distance"};
    wf::option_wrapper_t<int> workspace_gap{"overview/workspace_gap"};
    wf::option_wrapper_t<wf::color_t> workspace_background{"overview/workspace_background"};
    wf::option_wrapper_t<wf::activatorbinding_t> toggle_binding{"overview/toggle"};
    wf::option_wrapper_t<wf::animation_description_t> duration{"overview/duration"};
    wf::option_wrapper_t<double> workspace_scale{"overview/workspace_scale"};
    wf::option_wrapper_t<int> corner_radius{"overview/corner_radius"};
    wf::option_wrapper_t<int> spacing{"overview/spacing"};
    wf::option_wrapper_t<int> outer_margin{"overview/outer_margin"};
    wf::option_wrapper_t<double> max_scale{"overview/max_scale"};
    wf::option_wrapper_t<bool> include_minimized{"overview/include_minimized"};
    static constexpr double MINIMIZED_ALPHA = 0.5;
    wf::option_wrapper_t<double> dim{"overview/dim"};
    wf::option_wrapper_t<wf::color_t> background_color{"overview/background_color"};
    wf::option_wrapper_t<double> wallpaper_opacity{"overview/wallpaper_opacity"};
    wf::option_wrapper_t<int> wallpaper_blur{"overview/wallpaper_blur"};
    wf::option_wrapper_t<wf::color_t> highlight_color{"overview/highlight_color"};
    wf::option_wrapper_t<int> highlight_width{"overview/highlight_width"};
    wf::option_wrapper_t<int> highlight_radius{"overview/highlight_radius"};
    wf::option_wrapper_t<bool> show_title{"overview/show_title"};
    wf::option_wrapper_t<int> title_font_size{"overview/title_font_size"};
    wf::option_wrapper_t<bool> middle_click_close{"overview/middle_click_close"};

    /* Overview progress: 0 = desktop, 1 = fully open. */
    std::shared_ptr<wf::config::option_t<wf::animation_description_t>> progress_length =
        wf::create_option<wf::animation_description_t>({300, wf::animation::smoothing::circle, "circle"});
    wf::animation::simple_animation_t progress{progress_length};
    /* 0 -> 1 when windows move to a new layout (window opened/closed while open). */
    wf::animation::simple_animation_t relayout{duration};

    /* Horizontal position: f = 0 at ws.base, 1 at the neighbour in ws.dir. */
    std::shared_ptr<wf::config::option_t<wf::animation_description_t>> ws_length =
        wf::create_option<wf::animation_description_t>({300, wf::animation::smoothing::circle, "circle"});
    wf::animation::simple_animation_t ws_progress{ws_length};

    struct
    {
        /* Activated for a workspace swipe on the desktop (the overview has its own activation). */
        bool active = false;
        wf::point_t base{0, 0};
        int dir = 1;
        bool reachable   = false; /* base + dir exists */
        double raw_start = 0;     /* starting f before softening */
        double offset    = 0;     /* finger travel in the swipe direction, raw units */
    } ws;

    std::unique_ptr<wf::input_grab_t> grab;
    std::unique_ptr<wf::input_grab_t> ws_grab;
    std::shared_ptr<overview::stage_node_t> stage;
    bool hooks_set = false;

    /* Overview activated, transformers installed. */
    bool active = false;
    /* Where the overview is heading: true = open, false = closing (or closed). */
    bool target_open = false;
    /* Something changed and the stage must be updated on the next frame. */
    bool dirty = false;
    /* The layout changed under the pointer: re-pick the hovered window. */
    bool rehover = false;
    /* Update once more after the animations end. */
    bool settle_pass = false;
    /* We re-enabled the TOP layer (panels), which Wayfire hides under fullscreen windows. */
    bool panels_shown = false;
    /* The panels were hidden when the overview started: fade a copy in and out. */
    bool panels_fade = false;

    std::map<wayfire_toplevel_view, entry_t> entries;
    /* Top-level windows of the current row, in layout order. */
    std::vector<wayfire_toplevel_view> roots;
    /* Hovered / keyboard-selected window, highlighted. */
    wayfire_toplevel_view selected = nullptr;
    /* Window / workspace under the last button press, activated on release. */
    wayfire_toplevel_view pressed = nullptr;
    std::optional<wf::point_t> pressed_ws;

    /* Dragging a window to another workspace, like in GNOME. */
    struct
    {
        wayfire_toplevel_view view = nullptr; /* pressed, dragged or returning window */
        bool armed     = false;  /* button down on the window, not moved far enough yet */
        bool dragging  = false;  /* the window follows the pointer */
        bool returning = false;  /* dropped, gliding into its slot */
        wf::pointf_t press{0, 0};   /* output-local */
        wf::pointf_t pointer{0, 0}; /* output-local */
        wf::pointf_t grab{0.5, 0.5};   /* pointer position inside the window, as fractions */
        wf::geometry_t start{0, 0, 0, 0}; /* the window on its card when the drag started */
        wf::geometry_t from{0, 0, 0, 0};  /* where it was dropped */
        double from_alpha = 1.0;
    } drag;
    /* 0 -> 1: the dragged window shrinks and fades. */
    std::shared_ptr<wf::config::option_t<wf::animation_description_t>> drag_shrink_length =
        wf::create_option<wf::animation_description_t>({DRAG_SCALE_MS, ease_out_quad, "ease-out-quad"});
    wf::animation::simple_animation_t drag_shrink{drag_shrink_length};
    /* 0 -> 1: from the drop point into its slot. */
    wf::animation::simple_animation_t drag_return{duration};

    /* Title label */
    wf::cairo_text_t label_text;
    std::string label_current;
    int label_max_width = 0;
    wf::dimensions_t label_size{0, 0};

    struct
    {
        bool tracking   = false; /* a swipe with the right finger count is ongoing */
        bool locked     = false; /* vertical swipe driving the overview */
        bool horizontal = false; /* horizontal swipe driving the workspace position */
        double sum_x    = 0, sum_y = 0;
        double raw_start  = 0;     /* overview progress at the start, before softening */
        bool towards_open = false; /* direction of a vertical swipe */
        double offset     = 0;     /* travel in the opening direction */
        struct sample_t
        {
            uint32_t time;
            double dx; /* raw horizontal delta */
            double dy; /* vertical delta, positive towards "open" */
        };
        std::deque<sample_t> history;
    } gesture;

    wf::plugin_activation_data_t grab_interface{
        .name = "overview",
        .capabilities = wf::CAPABILITY_MANAGE_DESKTOP | wf::CAPABILITY_GRAB_INPUT,
        .cancel = [=] () { finalize(); },
    };

    wf::plugin_activation_data_t ws_grab_interface{
        .name = "overview-workspace-swipe",
        .capabilities = wf::CAPABILITY_MANAGE_COMPOSITOR,
        .cancel = [=] () { ws_finish(); },
    };

  public:
    void init() override
    {
        grab    = std::make_unique<wf::input_grab_t>("overview", output, this, this, this);
        ws_grab = std::make_unique<wf::input_grab_t>("overview-workspace-swipe", output);
        output->add_activator(toggle_binding, &on_toggle);

        // Apply option changes live, also while the overview is open.
        for (auto *opt : {&workspace_scale, &max_scale, &dim, &wallpaper_opacity})
        {
            opt->set_callback(on_option_changed);
        }

        for (auto *opt : {&corner_radius, &spacing, &outer_margin, &wallpaper_blur, &highlight_width,
                          &highlight_radius, &workspace_gap})
        {
            opt->set_callback(on_option_changed);
        }

        background_color.set_callback(on_option_changed);
        highlight_color.set_callback(on_option_changed);
        workspace_background.set_callback(on_option_changed);

        wf::get_core().connect(&on_swipe_begin);
        wf::get_core().connect(&on_swipe_update);
        wf::get_core().connect(&on_swipe_end);
    }

    void fini() override
    {
        finalize();
        ws_finish();
        drop_stage();
        output->rem_binding(&on_toggle);
    }

    std::function<void()> on_option_changed = [=] ()
    {
        if (active)
        {
            layout();
        }

        if (stage)
        {
            mark_dirty();
        }
    };

    /* ---------------------------------------------------------------- */
    /* Binding                                                           */
    /* ---------------------------------------------------------------- */

    wf::activator_callback on_toggle = [=] (const wf::activator_data_t&)
    {
        if (active && target_open)
        {
            close(nullptr);
            return true;
        }

        if (ws.active || !begin())
        {
            return false;
        }

        open();
        return true;
    };

    /* ---------------------------------------------------------------- */
    /* Gestures                                                          */
    /* ---------------------------------------------------------------- */

    template<class T> using input_event = wf::input_event_signal<T>;

    wf::signal::connection_t<input_event<wlr_pointer_swipe_begin_event>> on_swipe_begin =
        [=] (input_event<wlr_pointer_swipe_begin_event> *ev)
    {
        gesture.tracking   = false;
        gesture.locked     = false;
        gesture.horizontal = false;
        if ((int)ev->event->fingers != fingers)
        {
            return;
        }

        // Plugins are per output but gestures are global: only the output with the cursor reacts.
        if (!(output->get_relative_geometry() & output->get_cursor_position()))
        {
            return;
        }

        gesture.tracking = true;
        gesture.sum_x    = gesture.sum_y = 0;
        gesture.offset   = 0;
        gesture.history.clear();
    };

    wf::signal::connection_t<input_event<wlr_pointer_swipe_update_event>> on_swipe_update =
        [=] (input_event<wlr_pointer_swipe_update_event> *ev)
    {
        if (!gesture.tracking)
        {
            return;
        }

        // Positive = towards "open" (up, unless inverted).
        const double d = invert ? ev->event->dy : -ev->event->dy;
        gesture.history.push_back({ev->event->time_msec, ev->event->dx, d});
        trim_history(ev->event->time_msec);

        if (gesture.horizontal)
        {
            ws.offset += -ev->event->dx * ws.dir;
            ws_update();
            return;
        }

        if (gesture.locked)
        {
            gesture.offset += d;
            overview_update();
            return;
        }

        gesture.sum_x += ev->event->dx;
        gesture.sum_y += d;
        const double moved = std::hypot(gesture.sum_x, gesture.sum_y);
        const double drag_threshold = active ? ACTIVE_DRAG_THRESHOLD : DRAG_THRESHOLD;
        if (moved < drag_threshold)
        {
            return;
        }

        // Start moving from here: GNOME applies the motion up to the threshold
        // at once, which shows as a jump.
        const double carry = 1.0 - drag_threshold / moved;

        if (std::abs(gesture.sum_x) > std::abs(gesture.sum_y))
        {
            // Horizontal: switch workspaces (fingers left = workspace on the right).
            if (!workspace_swipe || (active && !target_open) || !ws_begin(gesture.sum_x < 0 ? 1 : -1))
            {
                gesture.tracking = false;
                return;
            }

            gesture.horizontal = true;
            ws.offset = -gesture.sum_x * carry * ws.dir;
            ws_update();
            return;
        }

        const bool towards_open = gesture.sum_y > 0;
        const bool is_open = active && target_open;
        if ((towards_open == is_open) || ws.active || !begin())
        {
            // Already open and swiping up, closed and swiping down, or busy.
            gesture.tracking = false;
            return;
        }

        gesture.locked = true;
        gesture.towards_open = towards_open;
        const double start = progress;
        gesture.raw_start = unsoften(start);
        gesture.offset    = gesture.sum_y * carry;
        progress.set(start, start); // the finger is in control now
        overview_update();
    };

    wf::signal::connection_t<input_event<wlr_pointer_swipe_end_event>> on_swipe_end =
        [=] (input_event<wlr_pointer_swipe_end_event> *ev)
    {
        const bool was_locked     = gesture.tracking && gesture.locked;
        const bool was_horizontal = gesture.tracking && gesture.horizontal;
        gesture.tracking   = false;
        gesture.locked     = false;
        gesture.horizontal = false;
        trim_history(ev->event->time_msec);

        if (was_horizontal)
        {
            ws_release(ev->event->cancelled);
        } else if (was_locked && active)
        {
            overview_release(ev->event->cancelled);
        }

        mark_dirty();
    };

    void trim_history(uint32_t now)
    {
        while (!gesture.history.empty() && (gesture.history.front().time + VELOCITY_WINDOW_MS < now))
        {
            gesture.history.pop_front();
        }
    }

    /* Same as GNOME's EventHistory.calculateVelocity(): units per ms. */
    double history_velocity(bool horizontal)
    {
        auto& h = gesture.history;
        if (h.size() < 2)
        {
            return 0.0;
        }

        const double period = (double)h.back().time - h.front().time;
        if (period <= 0)
        {
            return 0.0;
        }

        double total = 0;
        for (size_t i = 1; i < h.size(); i++)
        {
            total += horizontal ? h[i].dx : h[i].dy;
        }

        return total / period;
    }

    /**
     * Map raw finger progress in the swipe direction (0 = where it started
     * from, 1 = where it is heading) to displayed progress: linear, except
     * that the last `soft_zone` is damped and may stretch up to `overshoot`
     * past the end. Going backwards past the start stretches as well. If
     * there is nothing to go to, it only stretches.
     */
    double soften_forward(double r, bool reachable = true)
    {
        const double zone = std::clamp((double)soft_zone, 0.0, 0.5);
        const double over = std::max(0.0, (double)overshoot);
        if (!reachable)
        {
            return (r >= 0) ? rubber(r, over) : -rubber(-r, over);
        }

        const double knee = 1.0 - zone;
        if (r > knee)
        {
            return knee + rubber(r - knee, zone + over);
        }

        return (r < 0) ? -rubber(-r, over) : r;
    }

    double unsoften_forward(double p, bool reachable = true)
    {
        const double zone = std::clamp((double)soft_zone, 0.0, 0.5);
        const double over = std::max(0.0, (double)overshoot);
        if (!reachable)
        {
            return (p >= 0) ? rubber_inverse(p, over) : -rubber_inverse(-p, over);
        }

        const double knee = 1.0 - zone;
        if (p > knee)
        {
            return knee + rubber_inverse(p - knee, zone + over);
        }

        return (p < 0) ? -rubber_inverse(-p, over) : p;
    }

    /* Overview progress <-> progress in the direction of the vertical swipe. */
    double soften(double raw)
    {
        return gesture.towards_open ? soften_forward(raw) : 1.0 - soften_forward(1.0 - raw);
    }

    double unsoften(double p)
    {
        return gesture.towards_open ? unsoften_forward(p) : 1.0 - unsoften_forward(1.0 - p);
    }

    /**
     * Shared release logic, in swipe-direction coordinates (f: 0 = start,
     * 1 = destination; v: progress per ms in that direction). Returns whether
     * the swipe completes and fills in the finishing animation.
     */
    bool decide_release(double f, double v, bool reachable, bool cancelled,
        wf::animation_description_t& release)
    {
        // Where the motion would end if it kept going and slowed down with
        // friction: v * (d + d^2 + d^3 + ...) = v * d / (1 - d), d per ms.
        const double decel     = std::clamp((double)deceleration, 0.0, 0.9999);
        const double projected = std::clamp(f, 0.0, 1.0) + v * decel / (1.0 - decel);

        // The swipe wins once its projected end crosses `threshold` of the way.
        const double thr    = std::clamp((double)threshold, 0.0, 1.0);
        const bool complete = reachable && !cancelled && (projected >= thr);

        // Like GNOME: finish with ease-out-cubic whose initial speed equals the finger speed.
        const double end = complete ? 1.0 : 0.0;
        double speed     = v;
        if ((end - f) * speed <= 0)
        {
            speed = ANIMATION_BASE_VELOCITY;
        }

        double ms = std::abs((end - f) / speed) * DURATION_MULTIPLIER;
        ms = std::clamp(ms, MIN_RELEASE_MS, MAX_RELEASE_MS);
        release = {(int)ms, ease_out_cubic, "ease-out-cubic"};
        return complete;
    }

    void overview_update()
    {
        double raw = gesture.raw_start + gesture.offset / std::max(1.0, (double)swipe_distance);
        double p   = soften(raw);
        progress.set(p, p);
        mark_dirty();
    }

    void overview_release(bool cancelled)
    {
        const double p    = progress;
        const double sign = gesture.towards_open ? 1.0 : -1.0;
        const double f    = gesture.towards_open ? p : 1.0 - p;
        const double v    = sign * history_velocity(false) / std::max(1.0, (double)swipe_distance);

        wf::animation_description_t release;
        const bool complete = decide_release(f, v, true, cancelled, release);
        if (complete == gesture.towards_open)
        {
            open(release);
        } else
        {
            close(nullptr, release);
        }
    }

    /* ---------------------------------------------------------------- */
    /* Workspace position                                                */
    /* ---------------------------------------------------------------- */

    /* Horizontal position shown, in workspace columns (fractional while moving). */
    double ws_position()
    {
        return ws.base.x + ws.dir * (double)ws_progress;
    }

    bool ws_busy()
    {
        return ws.active || gesture.horizontal || ws_progress.running();
    }

    double current_pos()
    {
        return ws_busy() ? ws_position() : output->wset()->get_current_workspace().x;
    }

    /** Re-anchor at the current workspace in direction @dir, keeping the picture. */
    void ws_rebase(int dir)
    {
        const double pos = current_pos();
        auto grid = output->wset()->get_workspace_grid_size();
        ws.base = output->wset()->get_current_workspace();
        ws.dir  = dir;
        ws.reachable = (ws.base.x + dir >= 0) && (ws.base.x + dir < grid.width);
        const double f = (pos - ws.base.x) * dir;
        ws_progress.set(f, f);
    }

    /** Start (or take over) a horizontal swipe in direction @dir. */
    bool ws_begin(int dir)
    {
        if (!active && !ws.active)
        {
            if (!output->activate_plugin(&ws_grab_interface))
            {
                return false;
            }

            ws.active = true;
            ws_grab->grab_input(wf::scene::layer::OVERLAY);
        }

        ws_rebase(dir);
        ws.raw_start = unsoften_forward(ws_progress, ws.reachable);
        ws.offset    = 0;
        ensure_stage();
        return true;
    }

    void ws_update()
    {
        double raw = ws.raw_start + ws.offset / std::max(1.0, (double)workspace_swipe_distance);
        double f   = soften_forward(raw, ws.reachable);
        ws_progress.set(f, f);
        mark_dirty();
    }

    void ws_release(bool cancelled)
    {
        const double f = ws_progress;
        const double v = -ws.dir * history_velocity(true) /
            std::max(1.0, (double)workspace_swipe_distance);

        wf::animation_description_t release;
        const bool complete = decide_release(f, v, ws.reachable, cancelled, release);
        ws_length->set_value(release);
        if (complete)
        {
            // Same picture, re-anchored on the new workspace.
            ws.base.x += ws.dir;
            switch_workspace(ws.base.x);
            ws_progress.animate(f - 1.0, 0.0);
        } else
        {
            ws_progress.animate(f, 0.0);
        }

        rehover = true;
        mark_dirty();
    }

    /** Animate to workspace column @x (same row). */
    void ws_goto(int x, std::optional<wf::animation_description_t> anim = {})
    {
        auto cur = output->wset()->get_current_workspace();
        if (x == cur.x)
        {
            return;
        }

        const double from = current_pos();
        switch_workspace(x);
        ws.base = {x, cur.y};
        ws.dir  = (x > cur.x) ? 1 : -1;
        ws_length->set_value(anim.value_or(duration));
        ws_progress.animate((from - x) * ws.dir, 0.0);
        rehover = true;
        ensure_stage();
        mark_dirty();
    }

    void switch_workspace(int x)
    {
        auto cur  = output->wset()->get_current_workspace();
        auto grid = output->wset()->get_workspace_grid_size();
        x = std::clamp(x, 0, grid.width - 1);
        if (x != cur.x)
        {
            output->wset()->set_workspace({x, cur.y});
        }
    }

    void ws_finish()
    {
        if (!ws.active)
        {
            return;
        }

        ws.active = false;
        gesture.horizontal = false;
        ws_grab->ungrab_input();
        output->deactivate_plugin(&ws_grab_interface);
    }

    /* ---------------------------------------------------------------- */
    /* Overview lifecycle                                                */
    /* ---------------------------------------------------------------- */

    /** Activate the overview and install transformers. Progress stays where it is. */
    bool begin()
    {
        if (active)
        {
            return true;
        }

        if (!output->activate_plugin(&grab_interface))
        {
            return false;
        }

        active      = true;
        target_open = false;
        selected    = nullptr;
        pressed     = nullptr;
        pressed_ws.reset();
        progress.set(0, 0);

        output->connect(&on_view_mapped);
        output->connect(&on_view_disappeared);
        output->connect(&on_view_minimized);
        output->connect(&on_workspace_changed);
        output->connect(&on_workarea_changed);

        refresh();
        ensure_stage();
        grab->grab_input(wf::scene::layer::WORKSPACE);
        panels_fade = !output->node_for_layer(wf::scene::layer::TOP)->is_enabled();
        show_panels(!panels_fade);
        mark_dirty();
        return true;
    }

    /**
     * Wayfire disables the TOP layer while a fullscreen window is on top. In the
     * overview the panels should be there, so enable it on top of that: node
     * enabling is counted, so this pairs up with whatever Wayfire does meanwhile.
     */
    void show_panels(bool show)
    {
        if (show == panels_shown)
        {
            return;
        }

        panels_shown = show;
        wf::scene::set_node_enabled(output->node_for_layer(wf::scene::layer::TOP), show);
    }

    /** Animate to the fully open state. Uses the duration option unless @anim is given. */
    void open(std::optional<wf::animation_description_t> anim = {})
    {
        if (!active)
        {
            return;
        }

        target_open = true;
        rehover     = true;
        progress_length->set_value(anim.value_or(duration));
        progress.animate((double)progress, 1.0);
        if (!grab->is_grabbed())
        {
            grab->grab_input(wf::scene::layer::WORKSPACE);
        }

        mark_dirty();
    }

    /** Animate back to the desktop, optionally focusing @focus (switching to its workspace). */
    void close(wayfire_toplevel_view focus, std::optional<wf::animation_description_t> anim = {})
    {
        if (!active)
        {
            return;
        }

        target_open = false;
        pressed     = nullptr;
        pressed_ws.reset();
        end_drag();
        grab->ungrab_input();

        if (focus && entries.count(focus))
        {
            ws_goto(entries[focus].ws.x, anim);
        }

        if (focus)
        {
            if (focus->minimized)
            {
                wf::get_core().default_wm->minimize_request(focus, false);
            }

            wf::get_core().default_wm->focus_raise_view(focus);
        }

        progress_length->set_value(anim.value_or(duration));
        progress.animate((double)progress, 0.0);
        mark_dirty();
    }

    /** Remove the overview immediately. */
    void finalize()
    {
        if (!active)
        {
            return;
        }

        active      = false;
        target_open = false;
        gesture.locked = false;

        on_view_mapped.disconnect();
        on_view_disappeared.disconnect();
        on_view_minimized.disconnect();
        on_workspace_changed.disconnect();
        on_workarea_changed.disconnect();

        end_drag();
        while (!entries.empty())
        {
            remove_entry(entries.begin()->first);
        }

        roots.clear();
        selected = pressed = nullptr;
        pressed_ws.reset();
        label_current.clear();
        label_max_width = 0;

        grab->ungrab_input();
        output->deactivate_plugin(&grab_interface);
        show_panels(false);
        output->render->damage_whole();
    }

    void ensure_stage()
    {
        if (!stage)
        {
            stage = std::make_shared<overview::stage_node_t>(output);
            wf::scene::add_front(wf::get_core().scene()->layers[(int)wf::scene::layer::WORKSPACE], stage);
        }

        if (!hooks_set)
        {
            output->render->add_effect(&pre_hook, wf::OUTPUT_EFFECT_PRE);
            output->render->add_effect(&post_hook, wf::OUTPUT_EFFECT_POST);
            hooks_set = true;
        }

        mark_dirty();
    }

    void drop_stage()
    {
        if (hooks_set)
        {
            output->render->rem_effect(&pre_hook);
            output->render->rem_effect(&post_hook);
            hooks_set = false;
        }

        if (stage)
        {
            wf::scene::remove_child(stage);
            stage.reset();
            output->render->damage_whole();
        }
    }

    /* ---------------------------------------------------------------- */
    /* Window set                                                        */
    /* ---------------------------------------------------------------- */

    /* Workspace of a window, by the center of its (untransformed) geometry. */
    wf::point_t workspace_of(wayfire_toplevel_view view)
    {
        auto cur = output->wset()->get_current_workspace();
        auto og  = output->get_relative_geometry();
        auto c   = center_of(view->get_geometry());
        return {cur.x + (int)std::floor(c.x / og.width), cur.y + (int)std::floor(c.y / og.height)};
    }

    /* Origin of workspace @vws in wset coordinates (relative to the current workspace). */
    wf::pointf_t ws_origin(wf::point_t vws)
    {
        auto cur = output->wset()->get_current_workspace();
        auto og  = output->get_relative_geometry();
        return {(vws.x - cur.x) * og.width, (vws.y - cur.y) * og.height};
    }

    /** Top-level windows of every workspace in the current row, in a stable order. */
    std::vector<wayfire_toplevel_view> collect_roots()
    {
        uint32_t flags = wf::WSET_MAPPED_ONLY;
        if (!include_minimized)
        {
            flags |= wf::WSET_EXCLUDE_MINIMIZED;
        }

        auto cur  = output->wset()->get_current_workspace();
        auto grid = output->wset()->get_workspace_grid_size();
        std::vector<wayfire_toplevel_view> result;
        for (auto& view : output->wset()->get_views(flags))
        {
            if (view->parent || (view->role != wf::VIEW_ROLE_TOPLEVEL))
            {
                continue;
            }

            auto g = view->get_geometry();
            if ((g.width <= 0) || (g.height <= 0))
            {
                continue;
            }

            auto vws = workspace_of(view);
            if ((vws.y == cur.y) && (vws.x >= 0) && (vws.x < grid.width))
            {
                result.push_back(view);
            }
        }

        // Oldest window first, so the order never changes when windows move or get focus.
        std::sort(result.begin(), result.end(), [] (auto a, auto b) { return a->get_id() < b->get_id(); });
        return result;
    }

    void add_entry(wayfire_toplevel_view view)
    {
        if (entries.count(view))
        {
            return;
        }

        auto& e = entries[view];
        e.tr = std::make_shared<wf::scene::view_2d_transformer_t>(view);
        view->get_transformed_node()->add_transformer(e.tr, wf::TRANSFORMER_2D + 1, TRANSFORMER_NAME);
        if (view->minimized)
        {
            e.tr->alpha = 0.0;
            wf::scene::set_node_enabled(view->get_root_node(), true);
            e.was_minimized = true;
        }

        view->connect(&on_geometry_changed);
    }

    void remove_entry(wayfire_toplevel_view view)
    {
        auto it = entries.find(view);
        if (it == entries.end())
        {
            return;
        }

        view->disconnect(&on_geometry_changed);
        view->get_transformed_node()->rem_transformer(TRANSFORMER_NAME);
        if (it->second.was_minimized && view->minimized)
        {
            wf::scene::set_node_enabled(view->get_root_node(), false);
        }

        entries.erase(it);
        if (selected == view)
        {
            selected = nullptr;
        }

        if (pressed == view)
        {
            pressed = nullptr;
        }

        if (drag.view == view)
        {
            end_drag();
        }
    }

    /** Sync the transformed windows with the windows of the current row and relayout. */
    void refresh()
    {
        if (!active)
        {
            return;
        }

        roots = collect_roots();

        std::vector<wayfire_toplevel_view> wanted;
        for (auto& root : roots)
        {
            for (auto& v : root->enumerate_views(false))
            {
                wanted.push_back(v);
            }
        }

        std::vector<wayfire_toplevel_view> stale;
        for (auto& [view, _] : entries)
        {
            if (std::find(wanted.begin(), wanted.end(), view) == wanted.end())
            {
                stale.push_back(view);
            }
        }

        for (auto& v : stale)
        {
            remove_entry(v);
        }

        for (auto& v : wanted)
        {
            add_entry(v);
        }

        for (auto& root : roots)
        {
            entries[root].ws = workspace_of(root);
        }

        layout();
        mark_dirty();
    }

    /* ---------------------------------------------------------------- */
    /* Layout                                                            */
    /* ---------------------------------------------------------------- */

    void layout()
    {
        // Windows already on screen glide from where they are now to their new slot.
        const bool animate = (double)progress > 0.0;
        for (auto& v : roots)
        {
            auto& e = entries[v];
            e.prev_target = e.has_target ? effective_target(e) : e.prev_target;
        }

        std::map<std::pair<int, int>, std::vector<wayfire_toplevel_view>> per_ws;
        for (auto& v : roots)
        {
            auto w = entries[v].ws;
            per_ws[{w.x, w.y}].push_back(v);
        }

        bool moved = false;
        for (auto& [_, views] : per_ws)
        {
            layout_workspace(views);
            for (auto& v : views)
            {
                auto& e = entries[v];
                if (!e.has_target || !animate)
                {
                    e.prev_target = e.target;
                    e.has_target  = true;
                }

                moved |= (e.prev_target != e.target);
            }
        }

        if (moved)
        {
            relayout.animate(0.0, 1.0);
        }

        rehover = true;
    }

    /**
     * Arrange the windows of one workspace in rows, in the given order. All
     * windows share one scale factor so their relative sizes stay intact; the
     * row count giving the biggest scale wins. Targets are workspace-local.
     */
    void layout_workspace(const std::vector<wayfire_toplevel_view>& order)
    {
        if (order.empty())
        {
            return;
        }

        auto area = output->workarea->get_workarea();
        const double margin = outer_margin;
        area.x += margin;
        area.y += margin;
        area.width  = std::max(1.0, area.width - 2 * margin);
        area.height = std::max(1.0, area.height - 2 * margin);
        const double gap = spacing;

        const int n = order.size();
        std::vector<std::vector<wayfire_toplevel_view>> best_rows;
        double best_scale = -1;
        for (int r = 1; r <= n; r++)
        {
            // r rows of (nearly) equal count, in order; extra windows go to the top rows.
            std::vector<std::vector<wayfire_toplevel_view>> rows(r);
            int idx = 0;
            for (int i = 0; i < r; i++)
            {
                int count = n / r + (i < n % r ? 1 : 0);
                for (int k = 0; k < count; k++)
                {
                    rows[i].push_back(order[idx++]);
                }
            }

            double scale   = max_scale;
            double total_h = 0;
            for (auto& row : rows)
            {
                double w = 0, h = 0;
                for (auto& v : row)
                {
                    auto g = v->get_geometry();
                    w += g.width;
                    h  = std::max(h, (double)g.height);
                }

                scale    = std::min(scale, (area.width - gap * (row.size() - 1)) / std::max(1.0, w));
                total_h += h;
            }

            scale = std::min(scale, (area.height - gap * (r - 1)) / std::max(1.0, total_h));
            scale = std::max(scale, 0.01);
            if (scale > best_scale + 1e-6)
            {
                best_scale = scale;
                best_rows  = std::move(rows);
            }
        }

        const double s = best_scale;
        double total_h = gap * (best_rows.size() - 1);
        for (auto& row : best_rows)
        {
            double h = 0;
            for (auto& v : row)
            {
                h = std::max(h, (double)v->get_geometry().height);
            }

            total_h += h * s;
        }

        double y = area.y + (area.height - total_h) / 2.0;
        for (auto& row : best_rows)
        {
            double row_w = gap * (row.size() - 1);
            double row_h = 0;
            for (auto& v : row)
            {
                auto g = v->get_geometry();
                row_w += g.width * s;
                row_h  = std::max(row_h, g.height * s);
            }

            double x = area.x + (area.width - row_w) / 2.0;
            for (auto& v : row)
            {
                auto g = v->get_geometry();
                double w = g.width * s, h = g.height * s;
                entries[v].target = {x, y + (row_h - h) / 2.0, w, h};
                x += w + gap;
            }

            y += row_h + gap;
        }
    }

    /* Where a window sits when fully open, taking a running relayout into account. */
    wf::geometry_t effective_target(const entry_t& e)
    {
        double t = relayout.running() ? std::clamp((double)relayout, 0.0, 1.0) : 1.0;
        return lerp(e.prev_target, e.target, t);
    }

    /* ---------------------------------------------------------------- */
    /* Cards                                                             */
    /* ---------------------------------------------------------------- */

    /* The current workspace's card: full screen at p = 0, zoomed out at p = 1. */
    wf::geometry_t base_card(double p)
    {
        auto full = output->get_relative_geometry();
        auto wa   = output->workarea->get_workarea();
        double z  = std::clamp((double)workspace_scale, 0.1, 1.0);
        z = std::min({z, wa.width / full.width, wa.height / full.height});
        wf::geometry_t target{
            wa.x + (wa.width - full.width * z) / 2.0,
            wa.y + (wa.height - full.height * z) / 2.0,
            full.width * z, full.height * z,
        };
        return lerp(full, target, p);
    }

    /* Card of workspace column @x, at overview progress @p and horizontal position @pos. */
    wf::geometry_t card_rect(int x, double p, double pos)
    {
        auto base   = base_card(p);
        double step = base.width + workspace_gap;
        return offset(base, (x - pos) * step, 0);
    }

    std::vector<overview::card_t> visible_cards(double p, double pos)
    {
        std::vector<overview::card_t> cards;
        auto full = output->get_relative_geometry();
        auto cur  = output->wset()->get_current_workspace();
        auto grid = output->wset()->get_workspace_grid_size();
        for (int x = 0; x < grid.width; x++)
        {
            auto r = card_rect(x, p, pos);
            if ((r.x < full.width) && (r.x + r.width > 0))
            {
                cards.push_back({{x, cur.y}, r});
            }
        }

        return cards;
    }

    /* Workspace-local rect on the card of workspace @vws -> output-local rect. */
    wf::geometry_t on_card(wf::point_t vws, wf::geometry_t local, double p, double pos)
    {
        auto full = output->get_relative_geometry();
        return wf::scale_box(full, card_rect(vws.x, p, pos), local);
    }

    /* ---------------------------------------------------------------- */
    /* Per-frame update                                                  */
    /* ---------------------------------------------------------------- */

    void mark_dirty()
    {
        dirty = true;
        output->render->schedule_redraw();
    }

    static bool near(double a, double b)
    {
        return std::abs(a - b) < 1e-4;
    }

    void set_transform(wayfire_toplevel_view view, entry_t& e, double s, wf::pointf_t t, double alpha)
    {
        auto& tr = *e.tr;
        if (near(tr.scale_x, s) && near(tr.scale_y, s) && near(tr.translation_x, t.x) &&
            near(tr.translation_y, t.y) && near(tr.alpha, alpha))
        {
            return;
        }

        view->get_transformed_node()->begin_transform_update();
        tr.scale_x = tr.scale_y = s;
        tr.translation_x = t.x;
        tr.translation_y = t.y;
        tr.alpha = alpha;
        view->get_transformed_node()->end_transform_update();
    }

    /* Move the windows inside their workspaces according to the overview progress. */
    void apply_transforms(double p)
    {
        const double pc = std::clamp(p, 0.0, 1.0);
        for (auto& root : roots)
        {
            auto it = entries.find(root);
            if (it == entries.end())
            {
                continue;
            }

            auto& e = it->second;
            auto o  = ws_origin(e.ws);
            auto g  = root->get_geometry();
            double gw = std::max(1.0, (double)g.width), gh = std::max(1.0, (double)g.height);

            // The 2D transformer scales around the center of the window geometry,
            // so scale and move that rectangle towards its target.
            auto target = offset(effective_target(e), o.x, o.y);
            double target_s = std::min(target.width / gw, target.height / gh);
            double s = 1.0 + (target_s - 1.0) * p;
            auto gc  = center_of(g);
            auto tc  = center_of(target);
            wf::pointf_t cp{gc.x + (tc.x - gc.x) * p, gc.y + (tc.y - gc.y) * p};
            wf::pointf_t t{cp.x - gc.x, cp.y - gc.y};
            // Minimized windows are shown with their last contents, dimmed (as in taskbar previews).
            double alpha = (e.was_minimized && root->minimized) ? pc * MINIMIZED_ALPHA : 1.0;
            e.current = {cp.x - gw * s / 2.0 - o.x, cp.y - gh * s / 2.0 - o.y, gw * s, gh * s};

            if ((root == drag.view) && drag_shown())
            {
                // Drawn on top of the cards, in output-local coordinates like the window itself.
                auto [r, a] = drag_state(p, current_pos());
                s = std::min(r.width / gw, r.height / gh);
                auto rc = center_of(r);
                t = {rc.x - gc.x, rc.y - gc.y};
                alpha = a;
            }

            set_transform(root, e, s, t, alpha);

            // Dialogs follow their parent as if they were part of it.
            for (auto& child : root->enumerate_views(false))
            {
                auto cit = entries.find(child);
                if ((child == root) || (cit == entries.end()))
                {
                    continue;
                }

                auto cc = center_of(child->get_geometry());
                wf::pointf_t ct{
                    gc.x + s * (cc.x - gc.x) + t.x - cc.x,
                    gc.y + s * (cc.y - gc.y) + t.y - cc.y,
                };
                set_transform(child, cit->second, s, ct, alpha);
            }
        }
    }

    void update_stage()
    {
        if (!stage)
        {
            return;
        }

        const double p   = active ? (double)progress : 0.0;
        const double pc  = std::clamp(p, 0.0, 1.0);
        const double pos = current_pos();

        if (active)
        {
            apply_transforms(p);
        }

        if (rehover && active && target_open && !relayout.running() && !ws_busy() && !drag_shown())
        {
            rehover = false;
            if (output == wf::get_core().seat->get_active_output())
            {
                selected = view_at(wf::get_core().get_cursor_position());
            }
        }

        auto& sp = stage->params;
        sp.cards  = visible_cards(p, pos);
        sp.radius = corner_radius * pc;
        // Behind the cards: the wallpaper fades to `wallpaper_opacity` over a solid color.
        const wf::color_t from = workspace_background, to = background_color;
        sp.base_color = {
            from.r + (to.r - from.r) * pc, from.g + (to.g - from.g) * pc,
            from.b + (to.b - from.b) * pc, 1.0,
        };
        const double opacity = std::clamp((double)wallpaper_opacity, 0.0, 1.0);
        sp.wallpaper_alpha = active ? 1.0 + (opacity - 1.0) * pc : 0.0;
        sp.wallpaper_blur  = wallpaper_blur;
        sp.dim = std::clamp((double)dim, 0.0, 1.0) * pc;

        // Panels hidden by a fullscreen window: a copy fades in while opening, the real
        // (clickable) ones take over once fully open, and the copy fades out on close.
        const bool open_settled = active && target_open && !progress.running() && !gesture.locked &&
            (p >= 1.0);
        if (active && panels_fade)
        {
            show_panels(open_settled);
        }

        sp.panels_alpha = (active && panels_fade && !open_settled) ? pc : 0.0;

        sp.frame.reset();
        sp.frame_occluders.clear();
        sp.label.reset();
        if (active && selected && entries.count(selected) && !drag_shown())
        {
            auto& e   = entries[selected];
            auto rect = on_card(e.ws, e.current, p, pos);
            auto c    = (wf::color_t)highlight_color;
            sp.frame = rect;
            sp.frame_color = {c.r, c.g, c.b, c.a * pc};
            sp.frame_width = highlight_width;
            sp.frame_radius = highlight_radius;
            sp.frame_occluders = occluders_of(selected, p, pos);

            auto full = output->get_relative_geometry();
            const bool on_screen = (rect.x >= 0) && (rect.x + rect.width <= full.width);
            const bool settled   = target_open && !progress.running() && !relayout.running() &&
                !ws_busy() && !gesture.locked && (p >= 1.0) && on_screen;
            if (show_title && settled)
            {
                update_label(rect);
                sp.label = label_text.get_texture();
                double x  = rect.x + (rect.width - label_size.width) / 2.0;
                double y  = rect.y + rect.height - label_size.height / 2.0;
                x = std::clamp(x, 0.0, std::max(0.0, full.width - label_size.width));
                y = std::clamp(y, 0.0, std::max(0.0, full.height - label_size.height));
                sp.label_rect = {std::round(x), std::round(y),
                    (double)label_size.width, (double)label_size.height};
            }
        }

        stage->damage();
    }

    /* Card rectangles of the windows stacked above @view on its workspace. */
    std::vector<wf::geometry_t> occluders_of(wayfire_toplevel_view view, double p, double pos)
    {
        std::vector<wf::geometry_t> result;
        auto& ws = entries[view].ws;
        // Front-most first: everything before @view is above it.
        for (auto& v : output->wset()->get_views(wf::WSET_MAPPED_ONLY | wf::WSET_SORT_STACKING))
        {
            if (v == view)
            {
                break;
            }

            auto it = entries.find(v);
            if ((it != entries.end()) && (it->second.ws == ws) &&
                (std::find(roots.begin(), roots.end(), v) != roots.end()))
            {
                result.push_back(on_card(ws, it->second.current, p, pos));
            }
        }

        return result;
    }

    void update_label(wf::geometry_t rect)
    {
        // Same padding as cairo_text_t: 10 logical pixels on each side.
        const int max_width = (int)std::max(80.0, rect.width);
        std::string title   = selected->get_title();
        if ((title == label_current) && (max_width == label_max_width))
        {
            return;
        }

        label_current   = title;
        label_max_width = max_width;

        const float scale = output->handle->scale;
        const double text_width = (max_width - 20.0) * scale;
        wf::cairo_text_t::params params(title_font_size,
            wf::color_t{0.08, 0.08, 0.08, 0.85}, wf::color_t{1, 1, 1, 1}, scale, {0, 0}, true, true);
        auto dims = label_text.render_text(fit_text(title, text_width, params), params);
        label_size = {(int)std::ceil(dims.width / scale), (int)std::ceil(dims.height / scale)};
    }

    /* @text, cut at the end with an ellipsis so that it is at most @width physical pixels wide. */
    static std::string fit_text(const std::string& text, double width, const wf::cairo_text_t::params& par)
    {
        auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        auto cr     = cairo_create(surface);
        auto layout = pango_cairo_create_layout(cr);
        // Same font as cairo_text_t::render_text().
        auto font = pango_font_description_from_string("sans-serif bold");
        pango_font_description_set_absolute_size(font, par.font_size * par.output_scale * PANGO_SCALE);
        pango_layout_set_font_description(layout, font);
        pango_layout_set_width(layout, (int)(std::max(1.0, width) * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, true);
        pango_layout_set_text(layout, text.c_str(), -1);

        // Collect the text Pango shows, with the ellipsis it inserted.
        std::string result;
        auto line = pango_layout_get_line_readonly(layout, 0);
        for (auto runs = line ? line->runs : nullptr; runs; runs = runs->next)
        {
            auto run = (PangoGlyphItem*)runs->data;
            if (run->item->analysis.flags & PANGO_ANALYSIS_FLAG_IS_ELLIPSIS)
            {
                result += "\u2026";
            } else
            {
                result.append(text, run->item->offset, run->item->length);
            }
        }

        pango_font_description_free(font);
        g_object_unref(layout);
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return line ? result : text;
    }

    bool animating()
    {
        return progress.running() || relayout.running() || ws_progress.running() ||
               drag_shrink.running() || drag_return.running();
    }

    wf::effect_hook_t pre_hook = [=] ()
    {
        const bool running = animating();
        if (dirty || running)
        {
            dirty = false;
            settle_pass |= running;
            update_stage();
        }
    };

    wf::effect_hook_t post_hook = [=] ()
    {
        if (animating())
        {
            output->render->schedule_redraw();
            return;
        }

        if (drag.returning)
        {
            end_drag();
        }

        if (active && !target_open && !gesture.locked)
        {
            finalize();
        }

        if (ws.active && !gesture.horizontal)
        {
            ws_finish();
        }

        if (!active && !ws.active && !gesture.horizontal)
        {
            drop_stage();
            return;
        }

        // Animations just finished: one more pass to show the title and re-pick the hovered window.
        if (settle_pass)
        {
            settle_pass = false;
            mark_dirty();
        }
    };

    /* ---------------------------------------------------------------- */
    /* Signals while the overview is active                              */
    /* ---------------------------------------------------------------- */

    wf::signal::connection_t<wf::view_mapped_signal> on_view_mapped = [=] (wf::view_mapped_signal *ev)
    {
        if (wf::toplevel_cast(ev->view))
        {
            refresh();
        }
    };

    wf::signal::connection_t<wf::view_disappeared_signal> on_view_disappeared =
        [=] (wf::view_disappeared_signal *ev)
    {
        auto view = wf::toplevel_cast(ev->view);
        if (view && view->minimized && view->is_mapped())
        {
            // Minimizing: handled once the state changed, see on_view_minimized.
            return;
        }

        if (view && entries.count(view))
        {
            remove_entry(view);
            refresh();
        }
    };

    /* Core has already shown or hidden the view's node when this fires. */
    wf::signal::connection_t<wf::view_minimized_signal> on_view_minimized =
        [=] (wf::view_minimized_signal *ev)
    {
        auto it = entries.find(ev->view);
        if (it != entries.end())
        {
            auto& e = it->second;
            if (ev->view->minimized && include_minimized && !e.was_minimized)
            {
                // Keep showing it in the overview, hide it again on close.
                wf::scene::set_node_enabled(ev->view->get_root_node(), true);
                e.was_minimized = true;
            } else if (ev->view->minimized && !include_minimized)
            {
                remove_entry(ev->view);
            } else if (!ev->view->minimized && e.was_minimized)
            {
                // Restored: core enabled the node itself, drop our extra enable.
                wf::scene::set_node_enabled(ev->view->get_root_node(), false);
                e.was_minimized = false;
            }
        }

        refresh();
    };

    wf::signal::connection_t<wf::workspace_changed_signal> on_workspace_changed = [=] (auto)
    {
        if (!ws_busy())
        {
            ws.base = output->wset()->get_current_workspace();
            ws_progress.set(0, 0);
        }

        refresh();
    };

    wf::signal::connection_t<wf::workarea_changed_signal> on_workarea_changed = [=] (auto)
    {
        layout();
        mark_dirty();
    };

    wf::signal::connection_t<wf::view_geometry_changed_signal> on_geometry_changed = [=] (auto)
    {
        layout();
        mark_dirty();
    };

    /* ---------------------------------------------------------------- */
    /* Input while open                                                  */
    /* ---------------------------------------------------------------- */

    /* Workspace whose card is under @global, if any. */
    std::optional<wf::point_t> card_at(wf::pointf_t global)
    {
        auto og = output->get_layout_geometry();
        wf::pointf_t local{global.x - og.x, global.y - og.y};
        for (auto& card : visible_cards(progress, current_pos()))
        {
            if (card.rect & local)
            {
                return card.ws;
            }
        }

        return {};
    }

    wayfire_toplevel_view view_at(wf::pointf_t global)
    {
        auto og = output->get_layout_geometry();
        wf::pointf_t local{global.x - og.x, global.y - og.y};
        const double p = progress, pos = current_pos();
        for (auto it = roots.rbegin(); it != roots.rend(); ++it)
        {
            auto e = entries.find(*it);
            if ((e != entries.end()) && (on_card(e->second.ws, e->second.current, p, pos) & local))
            {
                return *it;
            }
        }

        return nullptr;
    }

    void set_selected(wayfire_toplevel_view view)
    {
        if (view != selected)
        {
            selected = view;
            mark_dirty();
        }
    }

    void handle_pointer_motion(wf::pointf_t position, uint32_t) override
    {
        pointer_moved(position);
    }

    void handle_touch_motion(uint32_t, int finger_id, wf::pointf_t position) override
    {
        if (finger_id == 0)
        {
            pointer_moved(position);
        }
    }

    void pointer_moved(wf::pointf_t global)
    {
        if (!active || !target_open)
        {
            return;
        }

        auto local = to_local(global);
        if (drag.armed && (std::hypot(local.x - drag.press.x, local.y - drag.press.y) >= DND_THRESHOLD))
        {
            start_drag(local);
        }

        if (drag.dragging)
        {
            drag.pointer = local;
            mark_dirty();
        } else if (!drag_shown())
        {
            set_selected(view_at(global));
        }
    }

    wf::pointf_t to_local(wf::pointf_t global)
    {
        auto og = output->get_layout_geometry();
        return {global.x - og.x, global.y - og.y};
    }

    /* ---------------------------------------------------------------- */
    /* Dragging windows between workspaces                               */
    /* ---------------------------------------------------------------- */

    bool drag_shown()
    {
        return drag.view && (drag.dragging || drag.returning);
    }

    /* Rectangle (output-local) and opacity of the dragged window. */
    std::pair<wf::geometry_t, double> drag_state(double p, double pos)
    {
        if (drag.dragging)
        {
            // Shrink to at most DRAG_MAX_SIZE, keeping the same point under the pointer.
            const double k   = std::clamp((double)drag_shrink, 0.0, 1.0);
            const double big = std::max(drag.start.width, drag.start.height);
            const double to  = (big > DRAG_MAX_SIZE) ? DRAG_MAX_SIZE / big : 1.0;
            const double s   = 1.0 + (to - 1.0) * k;
            const double w   = drag.start.width * s, h = drag.start.height * s;
            return {{drag.pointer.x - drag.grab.x * w, drag.pointer.y - drag.grab.y * h, w, h},
                1.0 + (DRAG_OPACITY - 1.0) * k};
        }

        auto& e   = entries[drag.view];
        auto slot = on_card(e.ws, e.current, p, pos);
        const double t = std::clamp((double)drag_return, 0.0, 1.0);
        return {lerp(drag.from, slot, t), drag.from_alpha + (1.0 - drag.from_alpha) * t};
    }

    void start_drag(wf::pointf_t local)
    {
        auto& e    = entries[drag.view];
        drag.start = on_card(e.ws, e.current, progress, current_pos());
        drag.grab  = {
            std::clamp((drag.press.x - drag.start.x) / std::max(1.0, drag.start.width), 0.0, 1.0),
            std::clamp((drag.press.y - drag.start.y) / std::max(1.0, drag.start.height), 0.0, 1.0),
        };
        drag.pointer  = local;
        drag.armed    = false;
        drag.dragging = true;
        drag_shrink.animate(0.0, 1.0);

        // A drag is not a click.
        pressed = nullptr;
        pressed_ws.reset();
        selected = nullptr;
        ensure_stage();
        stage->set_floating(drag.view->get_root_node());
        mark_dirty();
    }

    /* Drop the dragged window at @global: onto another workspace's card, or back into its slot. */
    void drop(wf::pointf_t global)
    {
        auto [r, a] = drag_state(progress, current_pos());
        drag.from       = r;
        drag.from_alpha = a;
        drag.dragging   = false;
        drag.returning  = true;

        auto card = card_at(global);
        auto& e   = entries[drag.view];
        if (card && ((card->x != e.ws.x) || (card->y != e.ws.y)))
        {
            move_to_workspace(drag.view, *card);
        }

        drag_return.animate(0.0, 1.0);
        mark_dirty();
    }

    /* Move @view to workspace @ws, keeping its position within the workspace. */
    void move_to_workspace(wayfire_toplevel_view view, wf::point_t ws)
    {
        auto& e   = entries[view];
        auto full = output->get_relative_geometry();
        auto g    = view->get_geometry();
        view->move(g.x + (ws.x - e.ws.x) * full.width, g.y + (ws.y - e.ws.y) * full.height);
        e.ws = ws;
        layout();
    }

    void end_drag()
    {
        const bool shown = drag_shown();
        drag.view     = nullptr;
        drag.armed    = drag.dragging = drag.returning = false;
        drag_shrink.set(0, 0);
        drag_return.set(0, 0);
        if (stage)
        {
            stage->set_floating(nullptr);
        }

        if (shown)
        {
            rehover = true;
            mark_dirty();
        }
    }

    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        process_button(ev.button, ev.state == WL_POINTER_BUTTON_STATE_PRESSED,
            wf::get_core().get_cursor_position());
    }

    void handle_touch_down(uint32_t, int finger_id, wf::pointf_t pos) override
    {
        if (finger_id == 0)
        {
            set_selected(view_at(pos));
            process_button(BTN_LEFT, true, pos);
        }
    }

    void handle_touch_up(uint32_t, int finger_id, wf::pointf_t pos) override
    {
        if (finger_id == 0)
        {
            process_button(BTN_LEFT, false, pos);
        }
    }

    void process_button(uint32_t button, bool press, wf::pointf_t pos)
    {
        if (!active || !target_open)
        {
            return;
        }

        auto view = view_at(pos);
        auto card = card_at(pos);
        if (press)
        {
            pressed    = view;
            pressed_ws = card;
            if ((button == BTN_LEFT) && view && !drag_shown())
            {
                drag.view  = view;
                drag.armed = true;
                drag.press = to_local(pos);
            }

            return;
        }

        if (button == BTN_LEFT)
        {
            if (drag.dragging)
            {
                drop(pos);
                return;
            }

            if (drag.armed)
            {
                drag.armed = false;
                drag.view  = nullptr;
            }
        }

        // Act on release, and only if it happened over what was pressed.
        const bool same_card = (card.has_value() == pressed_ws.has_value()) &&
            (!card || (card->x == pressed_ws->x));
        const bool same = (view == pressed) && same_card;
        pressed = nullptr;
        pressed_ws.reset();
        if (!same)
        {
            return;
        }

        auto cur = output->wset()->get_current_workspace();
        if (button == BTN_LEFT)
        {
            if (view)
            {
                close(view);
            } else if (card && (card->x != cur.x))
            {
                ws_goto(card->x); // another workspace: go there, stay in the overview
            } else
            {
                close(nullptr);
            }
        } else if ((button == BTN_MIDDLE) && view && middle_click_close)
        {
            view->close();
        }
    }

    void handle_keyboard_key(wf::seat_t*, wlr_keyboard_key_event ev) override
    {
        if (!active || !target_open || (ev.state != WL_KEYBOARD_KEY_STATE_PRESSED))
        {
            return;
        }

        switch (ev.keycode)
        {
          case KEY_ESC:
            close(nullptr);
            break;

          case KEY_ENTER:
          case KEY_KPENTER:
          case KEY_SPACE:
            close(selected);
            break;

          case KEY_LEFT:
            move_selection(-1, 0);
            break;

          case KEY_RIGHT:
            move_selection(1, 0);
            break;

          case KEY_UP:
            move_selection(0, -1);
            break;

          case KEY_DOWN:
            move_selection(0, 1);
            break;

          default:
            break;
        }
    }

    /** Select the nearest window of the current workspace in the given direction. */
    void move_selection(int dx, int dy)
    {
        auto cur = output->wset()->get_current_workspace();
        std::vector<wayfire_toplevel_view> here;
        for (auto& v : roots)
        {
            if ((entries[v].ws.x == cur.x) && (entries[v].ws.y == cur.y))
            {
                here.push_back(v);
            }
        }

        if (here.empty())
        {
            return;
        }

        if (!selected || (std::find(here.begin(), here.end(), selected) == here.end()))
        {
            auto active_view = wf::toplevel_cast(wf::get_active_view_for_output(output));
            active_view = active_view ? wf::find_topmost_parent(active_view) : nullptr;
            bool found  = std::find(here.begin(), here.end(), active_view) != here.end();
            set_selected(found ? active_view : here.front());
            return;
        }

        auto from = center_of(entries[selected].target);
        wayfire_toplevel_view best = nullptr;
        double best_score = 1e18;
        for (auto& v : here)
        {
            if (v == selected)
            {
                continue;
            }

            auto c = center_of(entries[v].target);
            double along  = dx ? (c.x - from.x) * dx : (c.y - from.y) * dy;
            double across = dx ? std::abs(c.y - from.y) : std::abs(c.x - from.x);
            if (along <= 1.0)
            {
                continue;
            }

            double score = along + 2.0 * across;
            if (score < best_score)
            {
                best_score = score;
                best = v;
            }
        }

        if (best)
        {
            set_selected(best);
        }
    }
};

DECLARE_WAYFIRE_PLUGIN(wf::per_output_plugin_t<wayfire_overview>);
