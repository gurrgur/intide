/**
 * kinetic: snappy window animations for Wayfire.
 *
 * Open, close, minimize, restore, and every geometry change that comes with a
 * state change (maximize, unmaximize, tiling, fullscreen), in the spirit of
 * Windows 10/11.
 *
 * Every animation skips its start state: the first frame after the trigger
 * already shows the animation one frame interval in. Combined with fast
 * ease-out curves this reacts on the very next frame and still comes to a calm
 * stop. Geometry changes start once the client has drawn at its new size, and
 * cross-fade from a snapshot of the old contents.
 */
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <wayfire/core.hpp>
#include <wayfire/matcher.hpp>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/output.hpp>
#include <wayfire/per-output-plugin.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/render-manager.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/toplevel.hpp>
#include <wayfire/txn/transaction-manager.hpp>
#include <wayfire/view-transform.hpp>
#include <wayfire/view.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>

#include "curves.hpp"
#include "nodes.hpp"

namespace
{
using kinetic::channel_t;
using kinetic::curve_t;

constexpr const char *WINDOW_TRANSFORMER    = "kinetic-window";
constexpr const char *CROSSFADE_TRANSFORMER = "kinetic-crossfade";

/* Without a minimize hint (no taskbar told us where the window's button is),
 * minimize towards a box of this size at the bottom of the output. */
constexpr double FALLBACK_TARGET_SIZE = 48;

double now_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

/* One frame interval of the output, i.e. how far the first frame of an
 * animation skips ahead. */
double frame_ms(wf::output_t *output)
{
    int32_t refresh = output && output->handle ? output->handle->refresh : 0; /* mHz */
    return refresh > 0 ? 1e6 / refresh : 1000.0 / 60.0;
}

curve_t parse_curve(const std::string& name)
{
    curve_t curve;
    if (!curve_t::parse(name, curve))
    {
        LOGW("kinetic: unknown curve \"", name, "\", using out-expo");
    }

    return curve;
}

wf::pointf_t center_of(const wf::geometry_t& g)
{
    return {g.x + g.width / 2.0, g.y + g.height / 2.0};
}

wf::geometry_t lerp_box(const wf::geometry_t& a, const wf::geometry_t& b, double t)
{
    return {
        kinetic::lerp(a.x, b.x, t),
        kinetic::lerp(a.y, b.y, t),
        kinetic::lerp(a.width, b.width, t),
        kinetic::lerp(a.height, b.height, t),
    };
}

/* How a window is shown during open/close/minimize/restore, relative to its
 * real position: uniformly scaled around its center, moved, faded. */
struct visual_t
{
    double scale = 1, dx = 0, dy = 0, alpha = 1;
};

/* Mix two visuals: position/size by @motion, opacity by @fade. */
visual_t mix(const visual_t& a, const visual_t& b, double motion, double fade)
{
    return {
        kinetic::lerp(a.scale, b.scale, motion),
        kinetic::lerp(a.dx, b.dx, motion),
        kinetic::lerp(a.dy, b.dy, motion),
        kinetic::lerp(a.alpha, b.alpha, fade),
    };
}

enum class kind_t { OPEN, CLOSE, MINIMIZE, RESTORE, POPUP_IN, POPUP_OUT };

bool is_minimize_restore(kind_t kind)
{
    return (kind == kind_t::MINIMIZE) || (kind == kind_t::RESTORE);
}

/* The view is gone for good once this animation ends. */
bool is_closing(kind_t kind)
{
    return (kind == kind_t::CLOSE) || (kind == kind_t::POPUP_OUT);
}

/* Open, close, minimize or restore. */
struct window_anim_t
{
    kind_t kind;
    visual_t from, to;
    channel_t motion, fade;
    kinetic::clock_t clock;

    visual_t at(double elapsed) const
    {
        return mix(from, to, motion.progress(elapsed), fade.progress(elapsed));
    }

    bool done(double elapsed) const
    {
        return motion.done(elapsed) && fade.done(elapsed);
    }
};

/* Geometry change: the displayed window geometry goes from @from to wherever
 * the window is now. Following the live geometry (instead of a fixed target)
 * keeps up with windows that move during the animation, e.g. when a
 * maximized window is dragged off and restored under the pointer. */
struct geometry_anim_t
{
    wf::geometry_t from;
    channel_t channel;
    kinetic::clock_t clock;
};

/**
 * Everything kinetic does to one view. Holds a reference to the view, so a
 * closing view stays alive until its animation is done.
 */
struct view_state_t
{
    std::shared_ptr<wf::view_interface_t> view;

    std::optional<window_anim_t> window;
    visual_t shown; /* last visual put on screen */
    std::shared_ptr<kinetic::visual_transformer_t> window_tr;
    std::shared_ptr<kinetic::snapshot_node_t> snapshot;
    bool holds_enabled = false;

    std::optional<geometry_anim_t> geometry;
    std::shared_ptr<kinetic::crossfade_node_t> crossfade_tr;

    explicit view_state_t(wayfire_view v) : view(v->shared_from_this())
    {}

    ~view_state_t()
    {
        stop_geometry();
        stop_window();
    }

    view_state_t(const view_state_t&) = delete;
    view_state_t& operator =(const view_state_t&) = delete;

    bool idle() const
    {
        return !window && !geometry;
    }

    void start_window(window_anim_t anim)
    {
        /* Set before the transformer is added, so input never reaches a view animating out. */
        const bool accepts_input = !is_closing(anim.kind) && (anim.kind != kind_t::MINIMIZE);
        if (!window_tr)
        {
            window_tr = std::make_shared<kinetic::visual_transformer_t>(view);
            window_tr->accepts_input = accepts_input;
            view->get_transformed_node()->add_transformer(window_tr, wf::TRANSFORMER_HIGHLEVEL,
                WINDOW_TRANSFORMER);
        } else if (window_tr->accepts_input != accepts_input)
        {
            window_tr->accepts_input = accepts_input;
            wf::scene::update(view->get_transformed_node(), wf::scene::update_flag::INPUT_STATE);
        }

        if (!holds_enabled)
        {
            /* Keep the view visible while it animates out of view (minimized
             * or unmapped views are disabled by core). */
            wf::scene::set_node_enabled(view->get_root_node(), true);
            holds_enabled = true;
        }

        window = anim;
        apply_visual(anim.from);
    }

    void stop_window()
    {
        window.reset();
        if (snapshot)
        {
            wf::scene::remove_child(snapshot);
            snapshot.reset();
            wf::scene::set_node_enabled(view->get_root_node(), false);
        }

        /* Disable first: a view that animated out must not take input for a moment
         * between losing its transformer and being disabled. */
        if (holds_enabled)
        {
            wf::scene::set_node_enabled(view->get_root_node(), false);
            holds_enabled = false;
        }

        if (window_tr)
        {
            view->get_transformed_node()->rem_transformer(window_tr);
            window_tr.reset();
        }

        shown = {};
    }

    /* Freeze the view's contents before it unmaps and its surfaces go away. */
    void freeze_contents()
    {
        if (snapshot)
        {
            return;
        }

        auto parent = dynamic_cast<wf::scene::floating_inner_node_t*>(
            view->get_surface_root_node()->parent());
        if (!parent)
        {
            return;
        }

        snapshot = std::make_shared<kinetic::snapshot_node_t>(view);
        /* Unmapping disables the view once more (on top of minimizing, if
         * it was minimizing), so hold a second reference. */
        wf::scene::set_node_enabled(view->get_root_node(), true);
        wf::scene::add_front(
            std::dynamic_pointer_cast<wf::scene::floating_inner_node_t>(parent->shared_from_this()),
            snapshot);
    }

    void apply_visual(const visual_t& v)
    {
        auto tnode = view->get_transformed_node();
        tnode->begin_transform_update();
        window_tr->scale_x = v.scale;
        window_tr->scale_y = v.scale;
        window_tr->translation_x = v.dx;
        window_tr->translation_y = v.dy;
        window_tr->alpha = v.alpha;
        tnode->end_transform_update();
        shown = v;
    }

    /* Start (or redirect) a geometry animation. The view still shows its old
     * contents at its old geometry; the new state is applied right after. */
    void start_geometry(channel_t channel)
    {
        auto toplevel = wf::toplevel_cast(view);
        wf::geometry_t from;
        if (crossfade_tr && geometry && !geometry->clock.started)
        {
            /* Started but not shown yet (several transactions for the same
             * change): nothing to redirect. */
            geometry->channel = channel;
            return;
        }

        if (crossfade_tr)
        {
            /* Already animating: continue from what's on screen, with a fresh
             * snapshot of the current contents. No head start, the motion
             * is already under way. */
            from = crossfade_tr->displayed;
            crossfade_tr->capture();
            channel.head_start = 0;
        } else
        {
            crossfade_tr = std::make_shared<kinetic::crossfade_node_t>(toplevel);
            view->get_transformed_node()->add_transformer(crossfade_tr, wf::TRANSFORMER_2D,
                CROSSFADE_TRANSFORMER);
            from = toplevel->get_geometry();
        }

        crossfade_tr->displayed     = from;
        crossfade_tr->overlay_alpha = 1.0;
        geometry = geometry_anim_t{from, channel, {}};
    }

    void stop_geometry()
    {
        geometry.reset();
        if (crossfade_tr)
        {
            view->get_transformed_node()->rem_transformer(crossfade_tr);
            crossfade_tr.reset();
        }
    }

    /* Advance one frame. Returns false once there's nothing left to do. */
    bool step(double now, double skip)
    {
        if (window)
        {
            double elapsed = window->clock.elapsed(now, skip);
            apply_visual(window->at(elapsed));
            if (window->done(elapsed))
            {
                const bool closing = is_closing(window->kind);
                stop_window();
                if (closing)
                {
                    stop_geometry();
                    return false;
                }
            }
        }

        if (geometry && crossfade_tr)
        {
            double elapsed = geometry->clock.elapsed(now, skip);
            double p = geometry->channel.progress(elapsed);
            auto live = wf::toplevel_cast(view)->get_geometry();

            auto tnode = view->get_transformed_node();
            tnode->begin_transform_update();
            crossfade_tr->displayed     = lerp_box(geometry->from, live, p);
            crossfade_tr->overlay_alpha = 1.0 - p;
            tnode->end_transform_update();

            if (geometry->channel.done(elapsed))
            {
                stop_geometry();
            }
        }

        return !idle();
    }
};

/**
 * Transaction object that starts a geometry animation right before the
 * transaction is applied. At that point the client has already drawn its new
 * size, and the old contents are still on screen to take a snapshot from.
 */
class animation_start_t : public wf::txn::transaction_object_t
{
  public:
    using callback_t = std::function<void ()>;
    explicit animation_start_t(callback_t cb) : cb(std::move(cb))
    {}

    std::string stringify() const override
    {
        return "kinetic-animation-start";
    }

    void commit() override
    {
        wf::txn::emit_object_ready(this);
    }

    void prepare_apply() override
    {
        cb();
    }

    void apply() override
    {}

  private:
    callback_t cb;
};
}

class wayfire_kinetic : public wf::plugin_interface_t, public wf::per_output_tracker_mixin_t<>
{
    wf::view_matcher_t enabled_for{"kinetic/enabled_for"};
    wf::view_matcher_t popup_enabled_for{"kinetic/popup_enabled_for"};
    wf::option_wrapper_t<bool> skip_first_frame{"kinetic/skip_first_frame"};

    wf::option_wrapper_t<int> open_duration{"kinetic/open_duration"};
    wf::option_wrapper_t<std::string> open_curve{"kinetic/open_curve"};
    wf::option_wrapper_t<int> open_fade_duration{"kinetic/open_fade_duration"};
    wf::option_wrapper_t<std::string> open_fade_curve{"kinetic/open_fade_curve"};
    wf::option_wrapper_t<double> open_scale{"kinetic/open_scale"};
    wf::option_wrapper_t<double> open_offset{"kinetic/open_offset"};

    wf::option_wrapper_t<int> close_duration{"kinetic/close_duration"};
    wf::option_wrapper_t<std::string> close_curve{"kinetic/close_curve"};
    wf::option_wrapper_t<int> close_fade_duration{"kinetic/close_fade_duration"};
    wf::option_wrapper_t<std::string> close_fade_curve{"kinetic/close_fade_curve"};
    wf::option_wrapper_t<double> close_scale{"kinetic/close_scale"};
    wf::option_wrapper_t<double> close_offset{"kinetic/close_offset"};

    wf::option_wrapper_t<int> minimize_duration{"kinetic/minimize_duration"};
    wf::option_wrapper_t<std::string> minimize_curve{"kinetic/minimize_curve"};
    wf::option_wrapper_t<int> minimize_fade_duration{"kinetic/minimize_fade_duration"};
    wf::option_wrapper_t<std::string> minimize_fade_curve{"kinetic/minimize_fade_curve"};
    wf::option_wrapper_t<double> minimize_distance{"kinetic/minimize_distance"};

    wf::option_wrapper_t<int> restore_duration{"kinetic/restore_duration"};
    wf::option_wrapper_t<std::string> restore_curve{"kinetic/restore_curve"};
    wf::option_wrapper_t<int> restore_fade_duration{"kinetic/restore_fade_duration"};
    wf::option_wrapper_t<std::string> restore_fade_curve{"kinetic/restore_fade_curve"};
    wf::option_wrapper_t<double> restore_distance{"kinetic/restore_distance"};

    wf::option_wrapper_t<int> popup_fade_in_duration{"kinetic/popup_fade_in_duration"};
    wf::option_wrapper_t<std::string> popup_fade_in_curve{"kinetic/popup_fade_in_curve"};
    wf::option_wrapper_t<int> popup_fade_out_duration{"kinetic/popup_fade_out_duration"};
    wf::option_wrapper_t<std::string> popup_fade_out_curve{"kinetic/popup_fade_out_curve"};

    wf::option_wrapper_t<int> maximize_duration{"kinetic/maximize_duration"};
    wf::option_wrapper_t<std::string> maximize_curve{"kinetic/maximize_curve"};
    wf::option_wrapper_t<double> maximize_head_start{"kinetic/maximize_head_start"};

    wf::option_wrapper_t<int> fullscreen_duration{"kinetic/fullscreen_duration"};
    wf::option_wrapper_t<std::string> fullscreen_curve{"kinetic/fullscreen_curve"};
    wf::option_wrapper_t<double> fullscreen_head_start{"kinetic/fullscreen_head_start"};

    std::map<wf::view_interface_t*, std::unique_ptr<view_state_t>> states;
    std::map<wf::output_t*, std::unique_ptr<wf::effect_hook_t>> hooks;

    /* Lets pending transaction objects find out whether we're still loaded. */
    std::shared_ptr<wayfire_kinetic*> self_ref = std::make_shared<wayfire_kinetic*>(this);

  public:
    void init() override
    {
        init_output_tracking();
        wf::get_core().connect(&on_mapped);
        wf::get_core().connect(&on_pre_unmap);
        wf::get_core().connect(&on_unmapped);
        wf::get_core().tx_manager->connect(&on_new_transaction);
    }

    void fini() override
    {
        on_new_transaction.disconnect();
        fini_output_tracking();
        for (auto& [output, hook] : hooks)
        {
            output->render->rem_effect(hook.get());
        }

        hooks.clear();
        states.clear();
        self_ref.reset();
    }

    void handle_new_output(wf::output_t *output) override
    {
        auto hook = std::make_unique<wf::effect_hook_t>([=] { step(output); });
        output->render->add_effect(hook.get(), wf::OUTPUT_EFFECT_PRE);
        hooks[output] = std::move(hook);
        output->connect(&on_minimize_request);
    }

    void handle_output_removed(wf::output_t *output) override
    {
        if (hooks.count(output))
        {
            output->render->rem_effect(hooks[output].get());
            hooks.erase(output);
        }

        for (auto it = states.begin(); it != states.end();)
        {
            auto o = it->second->view->get_output();
            it = (!o || (o == output)) ? states.erase(it) : std::next(it);
        }
    }

  private:
    double skip_ms(wf::output_t *output)
    {
        return skip_first_frame ? frame_ms(output) : 0.0;
    }

    void step(wf::output_t *output)
    {
        if (states.empty())
        {
            return;
        }

        const double now = now_ms();
        const double skip = skip_ms(output);
        std::vector<wf::view_interface_t*> finished;
        for (auto& [key, st] : states)
        {
            auto o = st->view->get_output();
            if (!o)
            {
                finished.push_back(key);
            } else if (o == output)
            {
                /* Also retire animations started before overview entered. */
                if (output->is_plugin_active("overview") && st->window &&
                    is_minimize_restore(st->window->kind))
                {
                    st->stop_window();
                }

                if (!st->step(now, skip))
                {
                    finished.push_back(key);
                }
            }
        }

        /* Erasing may release the last reference of a closed view. */
        for (auto key : finished)
        {
            states.erase(key);
        }
    }

    view_state_t& state_for(wayfire_view view)
    {
        auto& st = states[view.get()];
        if (!st)
        {
            st = std::make_unique<view_state_t>(view);
        }

        return *st;
    }

    void drop_state(wayfire_view view)
    {
        states.erase(view.get());
    }

    void redraw(wayfire_view view)
    {
        if (auto output = view->get_output())
        {
            output->render->schedule_redraw();
        }
    }

    /* ---- open / close / minimize / restore ------------------------------ */

    /* The visual of a minimized window: shrunk into its taskbar button. */
    visual_t minimized_visual(wayfire_toplevel_view view)
    {
        auto g = view->get_geometry();
        auto hint = view->get_minimize_hint();
        wf::geometry_t target;
        if ((hint.width > 0) && (hint.height > 0))
        {
            target = {(double)hint.x, (double)hint.y, (double)hint.width, (double)hint.height};
        } else
        {
            auto og = view->get_output()->get_relative_geometry();
            target = {
                center_of(g).x - FALLBACK_TARGET_SIZE / 2, og.height - FALLBACK_TARGET_SIZE,
                FALLBACK_TARGET_SIZE, FALLBACK_TARGET_SIZE,
            };
        }

        visual_t v;
        if ((g.width > 0) && (g.height > 0))
        {
            v.scale = std::min(target.width / g.width, target.height / g.height);
        }

        v.dx    = center_of(target).x - center_of(g).x;
        v.dy    = center_of(target).y - center_of(g).y;
        v.alpha = 0;
        return v;
    }

    /* Start @kind on @view. If another window animation is running, continue
     * from what's on screen instead of jumping to the usual start. */
    void animate_window(wayfire_view view, kind_t kind)
    {
        /* Overview owns the visual until its closing transition finishes. */
        if (is_minimize_restore(kind) && view->get_output()->is_plugin_active("overview"))
        {
            auto it = states.find(view.get());
            if ((it != states.end()) && it->second->window &&
                is_minimize_restore(it->second->window->kind))
            {
                it->second->stop_window();
                redraw(view);
            }

            return;
        }

        window_anim_t anim;
        anim.kind = kind;
        auto toplevel = wf::toplevel_cast(view);
        switch (kind)
        {
          case kind_t::OPEN:
            anim.from   = {open_scale, 0, open_offset, 0};
            anim.to     = {};
            anim.motion = {(double)open_duration, parse_curve(open_curve)};
            anim.fade   = {(double)open_fade_duration, parse_curve(open_fade_curve)};
            break;

          case kind_t::CLOSE:
            anim.from   = {};
            anim.to     = {close_scale, 0, close_offset, 0};
            anim.motion = {(double)close_duration, parse_curve(close_curve)};
            anim.fade   = {(double)close_fade_duration, parse_curve(close_fade_curve)};
            break;

          case kind_t::MINIMIZE:
            anim.from   = {};
            anim.to     = mix({}, minimized_visual(toplevel), minimize_distance, 1.0);
            anim.motion = {(double)minimize_duration, parse_curve(minimize_curve)};
            anim.fade   = {(double)minimize_fade_duration, parse_curve(minimize_fade_curve)};
            break;

          case kind_t::RESTORE:
            anim.from   = mix({}, minimized_visual(toplevel), restore_distance, 1.0);
            anim.to     = {};
            anim.motion = {(double)restore_duration, parse_curve(restore_curve)};
            anim.fade   = {(double)restore_fade_duration, parse_curve(restore_fade_curve)};
            break;

          /* Popups (menus, tooltips) only fade, like kwin's fadingpopups. */
          case kind_t::POPUP_IN:
            anim.from = {1, 0, 0, 0};
            anim.to   = {};
            anim.fade = {(double)popup_fade_in_duration, parse_curve(popup_fade_in_curve)};
            break;

          case kind_t::POPUP_OUT:
            anim.from = {};
            anim.to   = {1, 0, 0, 0};
            anim.fade = {(double)popup_fade_out_duration, parse_curve(popup_fade_out_curve)};
            break;
        }

        if ((anim.motion.duration_ms <= 0) && (anim.fade.duration_ms <= 0))
        {
            return;
        }

        auto& st = state_for(view);
        if (st.window)
        {
            anim.from = st.shown;
        }

        st.start_window(anim);
        redraw(view);
    }

    bool should_animate(wayfire_view view)
    {
        return view && view->get_output() && enabled_for.matches(view);
    }

    bool is_popup(wayfire_view view)
    {
        return view && view->get_output() && popup_enabled_for.matches(view);
    }

    wf::signal::connection_t<wf::view_mapped_signal> on_mapped = [=] (wf::view_mapped_signal *ev)
    {
        if (is_popup(ev->view))
        {
            animate_window(ev->view, kind_t::POPUP_IN);
        } else if (should_animate(ev->view))
        {
            animate_window(ev->view, kind_t::OPEN);
        }
    };

    wf::signal::connection_t<wf::view_pre_unmap_signal> on_pre_unmap = [=] (wf::view_pre_unmap_signal *ev)
    {
        if (is_popup(ev->view))
        {
            if ((int)popup_fade_out_duration <= 0)
            {
                drop_state(ev->view);
                return;
            }

            state_for(ev->view).freeze_contents();
            animate_window(ev->view, kind_t::POPUP_OUT);
            return;
        }

        if (!should_animate(ev->view) || ((int)close_duration <= 0 && (int)close_fade_duration <= 0))
        {
            drop_state(ev->view);
            return;
        }

        auto toplevel = wf::toplevel_cast(ev->view);
        auto it = states.find(ev->view.get());
        const bool animating = (it != states.end()) && it->second->window;
        if (toplevel && toplevel->minimized && !animating)
        {
            /* Already out of sight, nothing to animate. */
            drop_state(ev->view);
            return;
        }

        auto& st = state_for(ev->view);
        if (animating && (st.window->kind == kind_t::MINIMIZE))
        {
            /* Closed while minimizing: let it finish shrinking away. */
            st.stop_geometry();
            st.freeze_contents();
            st.window->kind = kind_t::CLOSE;
            return;
        }

        /* The snapshot shows the plain contents; a running geometry animation
         * can't continue on top of it. */
        st.stop_geometry();
        st.freeze_contents();
        animate_window(ev->view, kind_t::CLOSE);
    };

    wf::signal::connection_t<wf::view_unmapped_signal> on_unmapped = [=] (wf::view_unmapped_signal *ev)
    {
        auto it = states.find(ev->view.get());
        if ((it != states.end()) &&
            !(it->second->window && is_closing(it->second->window->kind)))
        {
            states.erase(it);
        }
    };

    wf::signal::connection_t<wf::view_minimize_request_signal> on_minimize_request =
        [=] (wf::view_minimize_request_signal *ev)
    {
        /* Leave carried_out alone: core still does the actual (un)minimize. */
        if (!should_animate(ev->view))
        {
            return;
        }

        if (states.count(ev->view.get()))
        {
            states[ev->view.get()]->stop_geometry();
        }

        animate_window(ev->view, ev->state ? kind_t::MINIMIZE : kind_t::RESTORE);
    };

    /* ---- maximize / tile / fullscreen ----------------------------------- */

    /* A transaction changes a toplevel's tiled or fullscreen state: hook into
     * it, so that the animation starts when it is applied. */
    wf::signal::connection_t<wf::txn::new_transaction_signal> on_new_transaction =
        [=] (wf::txn::new_transaction_signal *ev)
    {
        auto objects = ev->tx->get_objects();
        for (auto& obj : objects)
        {
            auto toplevel = std::dynamic_pointer_cast<wf::toplevel_t>(obj);
            if (!toplevel)
            {
                continue;
            }

            const auto& cur  = toplevel->current();
            const auto& next = toplevel->pending();
            if (!cur.mapped || !next.mapped ||
                ((cur.tiled_edges == next.tiled_edges) && (cur.fullscreen == next.fullscreen)))
            {
                continue;
            }

            auto view = wf::find_view_for_toplevel(toplevel);
            if (!should_animate(view))
            {
                continue;
            }

            std::weak_ptr<wayfire_kinetic*> plugin = self_ref;
            std::weak_ptr<wf::view_interface_t> weak_view = view->weak_from_this();
            ev->tx->add_object(std::make_shared<animation_start_t>([plugin, weak_view, toplevel] ()
            {
                auto self = plugin.lock();
                auto view = wf::toplevel_cast(weak_view.lock().get());
                if (self && view)
                {
                    (*self)->on_state_applying(view, toplevel);
                }
            }));
        }
    };

    void on_state_applying(wayfire_toplevel_view view, std::shared_ptr<wf::toplevel_t> toplevel)
    {
        const auto& cur  = toplevel->current();
        const auto& next = toplevel->committed();
        const bool fullscreen = cur.fullscreen != next.fullscreen;
        if (((cur.tiled_edges == next.tiled_edges) && !fullscreen) || (cur.geometry == next.geometry) ||
            !view->is_mapped() || view->minimized || !view->get_output())
        {
            return;
        }

        channel_t channel = fullscreen ?
            channel_t{(double)fullscreen_duration, parse_curve(fullscreen_curve), fullscreen_head_start} :
            channel_t{(double)maximize_duration, parse_curve(maximize_curve), maximize_head_start};
        if (channel.duration_ms <= 0)
        {
            return;
        }

        state_for(view).start_geometry(channel);
        redraw(view);
    }
};

DECLARE_WAYFIRE_PLUGIN(wayfire_kinetic);
