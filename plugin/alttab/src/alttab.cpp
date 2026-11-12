/**
 * alttab: a Windows 11 / GNOME style window switcher for Wayfire.
 *
 * Hold Alt and press Tab to step through the windows in most-recently-used
 * order; release Alt to switch. A centered panel shows live thumbnails (or app
 * icons), but only after a short delay, so a quick Alt+Tab flips between the
 * two latest windows without anything flashing up.
 *
 * Alt+` does the same for the windows of the focused app only.
 */
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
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
#include <wayfire/util.hpp>
#include <wayfire/util/duration.hpp>
#include <wayfire/view-helpers.hpp>
#include <wayfire/view.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/workarea.hpp>
#include <wayfire/workspace-set.hpp>
#include <wayfire/plugins/common/input-grab.hpp>
#include <wayfire/plugins/common/key-repeat.hpp>
#include <wayfire/plugins/common/util.hpp>

#include "icons.hpp"
#include "../../common/background-jobs.hpp"
#include "../../common/text-warmup.hpp"
#include "layout.hpp"
#include "painter.hpp"
#include "panel-node.hpp"

namespace
{
constexpr double HEADER_HEIGHT = 28;
constexpr double CLOSE_SIZE    = 22;
constexpr double OPEN_ZOOM     = 0.96;
constexpr double HOVER_THRESHOLD = 6;
constexpr double SCROLL_STEP     = 15;

wf::geometry_t lerp(const wf::geometry_t& a, const wf::geometry_t& b, double t)
{
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.width + (b.width - a.width) * t,
        a.height + (b.height - a.height) * t,
    };
}

bool contains(const wf::geometry_t& g, wf::pointf_t p)
{
    return (p.x >= g.x) && (p.x < g.x + g.width) && (p.y >= g.y) && (p.y < g.y + g.height);
}

/** Last time anything in the window's tree (the window or its dialogs) had focus. */
uint64_t tree_focus_time(wayfire_toplevel_view root)
{
    uint64_t t = 0;
    for (auto& v : root->enumerate_views())
    {
        t = std::max(t, wf::get_focus_timestamp(v));
    }

    return t;
}

/** The view of the tree that had focus last, so switching back lands in an open dialog. */
wayfire_toplevel_view focus_target(wayfire_toplevel_view root)
{
    wayfire_toplevel_view best = root;
    for (auto& v : root->enumerate_views())
    {
        if (wf::get_focus_timestamp(v) > wf::get_focus_timestamp(best))
        {
            best = v;
        }
    }

    return best;
}
}

class wayfire_alttab : public wf::per_output_plugin_instance_t,
    public wf::keyboard_interaction_t,
    public wf::pointer_interaction_t
{
    /* Bindings */
    wf::option_wrapper_t<wf::activatorbinding_t> next_binding{"alttab/next"};
    wf::option_wrapper_t<wf::activatorbinding_t> prev_binding{"alttab/prev"};
    wf::option_wrapper_t<wf::activatorbinding_t> next_app_binding{"alttab/next_app_window"};
    wf::option_wrapper_t<wf::activatorbinding_t> prev_app_binding{"alttab/prev_app_window"};

    /* Behavior */
    wf::option_wrapper_t<std::string> style_opt{"alttab/style"};
    wf::option_wrapper_t<bool> all_workspaces{"alttab/all_workspaces"};
    wf::option_wrapper_t<bool> include_minimized{"alttab/include_minimized"};
    wf::option_wrapper_t<int> delay{"alttab/delay"};
    wf::option_wrapper_t<bool> hover_select{"alttab/hover_select"};
    wf::option_wrapper_t<bool> wrap_around{"alttab/wrap_around"};

    /* Appearance */
    wf::option_wrapper_t<int> thumbnail_height{"alttab/thumbnail_height"};
    wf::option_wrapper_t<int> icon_size{"alttab/icon_size"};
    wf::option_wrapper_t<double> max_width{"alttab/max_width"};
    wf::option_wrapper_t<double> dim{"alttab/dim"};
    wf::option_wrapper_t<int> blur{"alttab/blur"};
    wf::option_wrapper_t<wf::color_t> panel_color{"alttab/panel_color"};
    wf::option_wrapper_t<wf::color_t> text_color{"alttab/text_color"};
    wf::option_wrapper_t<wf::color_t> accent_color{"alttab/accent_color"};
    wf::option_wrapper_t<int> corner_radius{"alttab/corner_radius"};
    wf::option_wrapper_t<std::string> font{"alttab/font"};
    wf::option_wrapper_t<std::string> icon_theme{"alttab/icon_theme"};
    wf::option_wrapper_t<wf::animation_description_t> duration{"alttab/duration"};

    std::unique_ptr<wf::input_grab_t> grab;
    wf::plugin_activation_data_t grab_interface{
        .name = "alttab",
        .capabilities = wf::CAPABILITY_MANAGE_DESKTOP | wf::CAPABILITY_GRAB_INPUT,
        .cancel = [=] () { finish(nullptr); },
    };

    bool active = false;
    /* Activated without a held modifier (e.g. from IPC): stays open until Enter / click / Escape. */
    bool sticky = false;
    uint32_t activating_modifiers = 0;
    /* Only windows of this app are listed (Alt+`). */
    std::optional<std::string> app_filter;

    std::vector<wayfire_toplevel_view> views;
    int selected = 0;

    wf::wl_timer<false> show_timer;
    wf::key_repeat_t key_repeat;

    /* The panel, only while it is shown. */
    std::shared_ptr<alttab::panel_node_t> node;
    alttab::layout_result_t layout;
    alttab::theme_t theme;
    bool hooks_set = false;
    bool was_animating = false;
    bool close_hover = false;
    int pressed_tile = -1;
    std::optional<wf::pointf_t> pointer_start;
    bool pointer_moved = false;
    double scroll_sum  = 0;

    wf::animation::simple_animation_t open_anim{duration};
    wf::animation::simple_animation_t sel_anim{duration};
    wf::geometry_t sel_from{0, 0, 0, 0}, sel_to{0, 0, 0, 0};

  public:
    void init() override
    {
        grab = std::make_unique<wf::input_grab_t>("alttab", output, this, this, nullptr);
        wfde::warm_up_text(font);
        output->add_activator(next_binding, &on_next);
        output->add_activator(prev_binding, &on_prev);
        output->add_activator(next_app_binding, &on_next_app);
        output->add_activator(prev_app_binding, &on_prev_app);

        icon_theme.set_callback([=] ()
        {
            alttab::clear_icon_cache();
            icons_requested.clear();
        });
        output->connect(&on_view_mapped);
        for (auto& view : output->wset()->get_views())
        {
            warm_icon(view->get_app_id());
        }
    }

    void fini() override
    {
        on_view_mapped.disconnect();
        icon_jobs.reset();
        finish(nullptr);
        output->rem_binding(&on_next);
        output->rem_binding(&on_prev);
        output->rem_binding(&on_next_app);
        output->rem_binding(&on_prev_app);
    }

    /* ---------------------------------------------------------------- */
    /* Icon warm-up                                                      */
    /* ---------------------------------------------------------------- */

    /* The first icon lookup of an app scans desktop entries and icon themes and parses
     * SVGs (~50ms). That happens on a background thread when windows map; Alt+Tab then
     * finds the icons in the cache, and repaints its tiles if one arrives while open. */
    std::set<std::string> icons_requested;
    std::unique_ptr<wfde::background_jobs_t> icon_jobs = std::make_unique<wfde::background_jobs_t>();

    void warm_icon(const std::string& app_id)
    {
        if (app_id.empty() || !icons_requested.insert(app_id).second)
        {
            return;
        }

        icon_jobs->post([app_id, theme = (std::string)icon_theme] { alttab::lookup_app_icon(app_id, theme); },
            [this] ()
        {
            if (node && active)
            {
                rebuild();
            }
        });
    }

    wf::signal::connection_t<wf::view_mapped_signal> on_view_mapped = [=] (wf::view_mapped_signal *ev)
    {
        if (ev->view)
        {
            warm_icon(ev->view->get_app_id());
        }
    };

    /* ---------------------------------------------------------------- */
    /* Bindings                                                          */
    /* ---------------------------------------------------------------- */

    wf::activator_callback on_next = [=] (const wf::activator_data_t&) { return step(1, false); };
    wf::activator_callback on_prev = [=] (const wf::activator_data_t&) { return step(-1, false); };
    wf::activator_callback on_next_app = [=] (const wf::activator_data_t&) { return step(1, true); };
    wf::activator_callback on_prev_app = [=] (const wf::activator_data_t&) { return step(-1, true); };

    bool step(int dir, bool same_app)
    {
        if (active)
        {
            move_selection(dir);
            return true;
        }

        return begin(dir, same_app);
    }

    /* ---------------------------------------------------------------- */
    /* Window list                                                       */
    /* ---------------------------------------------------------------- */

    std::vector<wayfire_toplevel_view> collect_views()
    {
        uint32_t flags = wf::WSET_MAPPED_ONLY;
        if (!include_minimized)
        {
            flags |= wf::WSET_EXCLUDE_MINIMIZED;
        }

        if (!all_workspaces)
        {
            flags |= wf::WSET_CURRENT_WORKSPACE;
        }

        std::vector<wayfire_toplevel_view> result;
        for (auto& v : output->wset()->get_views(flags))
        {
            // Dialogs travel with their main window.
            if (v->parent || (v->role != wf::VIEW_ROLE_TOPLEVEL) || !v->is_mapped())
            {
                continue;
            }

            if (app_filter && (v->get_app_id() != *app_filter))
            {
                continue;
            }

            result.push_back(v);
        }

        // Most recently used first; minimized windows last, as they were put away on purpose.
        std::stable_sort(result.begin(), result.end(), [] (auto& a, auto& b)
        {
            if (a->minimized != b->minimized)
            {
                return !a->minimized;
            }

            return tree_focus_time(a) > tree_focus_time(b);
        });
        return result;
    }

    bool begin(int dir, bool same_app)
    {
        app_filter.reset();
        auto focused = wf::toplevel_cast(wf::get_active_view_for_output(output));
        if (same_app)
        {
            if (!focused)
            {
                return false;
            }

            app_filter = wf::find_topmost_parent(focused)->get_app_id();
        }

        views = collect_views();
        if (views.empty() || !output->activate_plugin(&grab_interface))
        {
            return false;
        }

        active = true;
        grab->grab_input(wf::scene::layer::OVERLAY);
        // Shift only picks the direction: letting go of it must not switch yet.
        activating_modifiers = wf::get_core().seat->get_keyboard_modifiers();
        if (activating_modifiers & ~(uint32_t)WLR_MODIFIER_SHIFT)
        {
            activating_modifiers &= ~(uint32_t)WLR_MODIFIER_SHIFT;
        }

        sticky = (activating_modifiers == 0);

        // Start on the focused window, so the first step goes to the one used before it.
        const bool first_is_focused = focused && (views[0] == wf::find_topmost_parent(focused));
        // Otherwise the first step forward lands on the most recent window.
        selected = (first_is_focused || (dir < 0)) ? 0 : -1;
        move_selection(dir, false);

        output->connect(&on_view_disappeared);
        if (sticky || (delay <= 0))
        {
            show();
        } else
        {
            show_timer.set_timeout(delay, [=] () { show(); });
        }

        return true;
    }

    /** End the switcher, focusing @chosen if given. */
    void finish(wayfire_toplevel_view chosen)
    {
        if (!active)
        {
            return;
        }

        active = false;
        show_timer.disconnect();
        key_repeat.disconnect();
        on_view_disappeared.disconnect();
        hide();

        // Focus before ungrabbing, so the chosen window gets the keyboard directly.
        if (chosen)
        {
            if (chosen->minimized)
            {
                wf::get_core().default_wm->minimize_request(chosen, false);
            }

            wf::get_core().default_wm->focus_raise_view(focus_target(chosen), true);
        }

        grab->ungrab_input();
        output->deactivate_plugin(&grab_interface);
        views.clear();
        app_filter.reset();
    }

    wayfire_toplevel_view selected_view()
    {
        return ((selected >= 0) && (selected < (int)views.size())) ? views[selected] : nullptr;
    }

    void move_selection(int dir, bool animate = true)
    {
        const int n = views.size();
        if (n == 0)
        {
            return;
        }

        int next = selected + dir;
        if (wrap_around)
        {
            next = ((next % n) + n) % n;
        } else
        {
            next = std::clamp(next, 0, n - 1);
        }

        select(next, animate);
    }

    void select(int index, bool animate = true)
    {
        if ((index < 0) || (index >= (int)views.size()))
        {
            return;
        }

        const bool changed = (index != selected);
        selected = index;
        if (node && changed)
        {
            update_selection(animate);
        }
    }

    wf::signal::connection_t<wf::view_disappeared_signal> on_view_disappeared =
        [=] (wf::view_disappeared_signal *ev)
    {
        auto view = wf::toplevel_cast(ev->view);
        auto it   = std::find(views.begin(), views.end(), view);
        if (it == views.end())
        {
            return;
        }

        const int index = it - views.begin();
        views.erase(it);
        if (views.empty())
        {
            finish(nullptr);
            return;
        }

        if ((index < selected) || (selected >= (int)views.size()))
        {
            selected = std::max(0, selected - 1);
        }

        if (node)
        {
            rebuild();
        }
    };

    wf::signal::connection_t<wf::view_title_changed_signal> on_title_changed =
        [=] (wf::view_title_changed_signal *ev)
    {
        // Terminals retitle a lot: repaint only that tile's text.
        auto it = std::find(views.begin(), views.end(), wf::toplevel_cast(ev->view));
        if (!node || (it == views.end()))
        {
            return;
        }

        const int i = it - views.begin();
        paint_tile(node->state.tiles[i]);
        if (i == selected)
        {
            update_label();
        }

        node->damage_all();
    };

    wf::signal::connection_t<wf::view_geometry_changed_signal> on_geometry_changed =
        [=] (wf::view_geometry_changed_signal *ev)
    {
        if (node)
        {
            rebuild();
        }
    };

    /* ---------------------------------------------------------------- */
    /* Panel                                                             */
    /* ---------------------------------------------------------------- */

    bool thumbnails() const
    {
        return std::string(style_opt) != "icons";
    }

    void load_theme()
    {
        theme.panel = panel_color;
        theme.text  = text_color;
        theme.selection_border = accent_color;
        wf::color_t a = accent_color;
        theme.selection_fill = {a.r, a.g, a.b, 0.16};
        theme.panel_radius = corner_radius;
        theme.tile_radius  = std::max(4.0, corner_radius * 0.6);
        theme.font = font;
        theme.icon_theme = icon_theme;
    }

    void show()
    {
        if (node || !active)
        {
            return;
        }

        node = std::make_shared<alttab::panel_node_t>(output);
        wf::scene::add_front(wf::get_core().scene()->layers[(int)wf::scene::layer::OVERLAY], node);
        for (auto& v : views)
        {
            v->connect(&on_title_changed);
            v->connect(&on_geometry_changed);
        }

        rebuild();
        pointer_start = cursor_local();
        open_anim.animate(0, 1);
        output->render->add_effect(&pre_hook, wf::OUTPUT_EFFECT_PRE);
        hooks_set = true;
        apply_animation();
    }

    void hide()
    {
        if (hooks_set)
        {
            output->render->rem_effect(&pre_hook);
            hooks_set = false;
        }

        on_title_changed.disconnect();
        on_geometry_changed.disconnect();
        if (node)
        {
            node->damage_all();
            wf::scene::remove_child(node);
            node.reset();
        }

        close_hover  = false;
        pressed_tile = -1;
        pointer_start.reset();
        pointer_moved = false;
        scroll_sum    = 0;
    }

    /** Lay out and paint everything for the current window list. */
    void rebuild()
    {
        load_theme();
        const float scale = output->handle->scale;
        const bool thumbs = thumbnails();

        alttab::layout_params_t p;
        p.style = thumbs ? alttab::style_t::THUMBNAILS : alttab::style_t::ICONS;
        p.area  = output->workarea->get_workarea();
        p.max_width     = max_width;
        p.content_size  = thumbs ? (double)thumbnail_height : (double)icon_size;
        p.min_content_size = thumbs ? 48 : 32;
        p.header_height = HEADER_HEIGHT;
        p.tile_padding  = thumbs ? 8 : 14;

        std::vector<double> aspects;
        for (auto& v : views)
        {
            auto g = v->get_geometry();
            aspects.push_back((g.height > 0) ? g.width / g.height : 1.0);
        }

        layout = alttab::compute_layout(p, aspects);

        auto& s = node->state;
        s.thumbnails   = thumbs;
        s.panel        = layout.panel;
        s.panel_radius = theme.panel_radius;
        s.blur         = blur;
        s.shadow       = theme.shadow;
        s.panel_tex    = alttab::paint_panel(layout.panel.width, layout.panel.height, scale, theme);
        s.thumb_radius = std::max(2.0, theme.tile_radius - 4);
        s.dim = dim;

        s.tiles.clear();
        for (size_t i = 0; i < views.size(); i++)
        {
            auto v  = views[i];
            auto& l = layout.tiles[i];
            alttab::tile_t t;
            t.view    = v;
            t.tile    = l.tile;
            t.header  = l.header;
            t.content = l.content;
            t.preview = l.preview;
            t.dimmed  = v->minimized;
            paint_tile(t);
            s.tiles.push_back(std::move(t));
        }

        selected = std::clamp(selected, 0, (int)views.size() - 1);
        sel_from = sel_to = layout.tiles[selected].tile;
        sel_anim.animate(1, 1);
        node->backdrop_changed();
        node->tiles_changed();
        update_selection(false);
    }

    void paint_tile(alttab::tile_t& t)
    {
        const float scale = output->handle->scale;
        auto v    = t.view;
        bool known;
        auto icon = alttab::cached_app_icon(v->get_app_id(), theme.icon_theme, known);
        if (!known)
        {
            warm_icon(v->get_app_id());
        }
        if (thumbnails())
        {
            t.header_tex = alttab::paint_header(t.header.width, t.header.height, scale, theme, icon,
                v->get_app_id(), v->get_title(), CLOSE_SIZE + 4);
            t.icon_tex = alttab::paint_icon(std::min({t.content.width, t.content.height, 64.0}), scale,
                icon, v->get_app_id());
        } else
        {
            t.icon_tex = alttab::paint_icon(t.content.width, scale, icon, v->get_app_id());
        }
    }

    /** Title strip below the icons (icons style). */
    void update_label()
    {
        auto& s = node->state;
        if (s.thumbnails)
        {
            s.label.reset();
            return;
        }

        s.label     = layout.label;
        s.label_tex = alttab::paint_label(layout.label.width, layout.label.height, output->handle->scale,
            theme, views[selected]->get_title());
    }

    /** Selection frame, close button and title label for the selected tile. */
    void update_selection(bool animate)
    {
        if (!node || layout.tiles.empty())
        {
            return;
        }

        const float scale = output->handle->scale;
        auto& s = node->state;
        auto& l = layout.tiles[selected];

        wf::geometry_t current = s.selection.value_or(l.tile);
        sel_from = animate ? current : l.tile;
        sel_to   = l.tile;
        if (animate)
        {
            sel_anim.animate(0, 1);
        } else
        {
            sel_anim.animate(1, 1);
        }

        if (!s.selection_tex.tex || (s.selection_tex.width != l.tile.width) ||
            (s.selection_tex.height != l.tile.height))
        {
            s.selection_tex = alttab::paint_selection(l.tile.width, l.tile.height, scale, theme);
        }

        close_hover = false;
        update_close_button();

        update_label();
        apply_animation();
        node->damage_all();
    }

    std::optional<wf::geometry_t> close_rect()
    {
        if (layout.tiles.empty())
        {
            return {};
        }

        auto& l = layout.tiles[selected];
        if (thumbnails())
        {
            return wf::geometry_t{l.header.x + l.header.width - CLOSE_SIZE,
                l.header.y + std::round((l.header.height - CLOSE_SIZE) / 2), CLOSE_SIZE, CLOSE_SIZE};
        }

        return wf::geometry_t{l.tile.x + l.tile.width - CLOSE_SIZE + 4, l.tile.y - 4, CLOSE_SIZE, CLOSE_SIZE};
    }

    void update_close_button()
    {
        auto& s = node->state;
        s.close_button = close_rect();
        s.close_tex    = alttab::paint_close_button(CLOSE_SIZE, output->handle->scale, close_hover);
    }

    void apply_animation()
    {
        if (!node)
        {
            return;
        }

        auto& s = node->state;
        const double o = open_anim;
        s.opacity = o;
        s.zoom    = OPEN_ZOOM + (1 - OPEN_ZOOM) * o;
        s.selection = lerp(sel_from, sel_to, sel_anim);
        if (!thumbnails() || !sel_anim.running())
        {
            s.close_button = close_rect();
        } else
        {
            s.close_button.reset();
        }
    }

    wf::effect_hook_t pre_hook = [=] ()
    {
        if (!node)
        {
            return;
        }

        const bool running = open_anim.running() || sel_anim.running();
        if (running || was_animating)
        {
            // One more frame after the end, to draw the final state.
            apply_animation();
            node->damage_all();
            output->render->schedule_redraw();
        }

        was_animating = running;
    };

    /* ---------------------------------------------------------------- */
    /* Input                                                             */
    /* ---------------------------------------------------------------- */

    void handle_keyboard_key(wf::seat_t*, wlr_keyboard_key_event ev) override
    {
        if (!active)
        {
            return;
        }

        const auto mod = wf::get_core().seat->modifier_from_keycode(ev.keycode);
        if (ev.state == WL_KEYBOARD_KEY_STATE_RELEASED)
        {
            key_repeat.disconnect();
            if (!sticky && (mod & activating_modifiers))
            {
                finish(selected_view());
            }

            return;
        }

        if (handle_key(ev.keycode))
        {
            key_repeat.set_callback(ev.keycode, [=] (uint32_t key)
            {
                return active && handle_key(key, true);
            });
        }
    }

    /** Returns whether the key should repeat. */
    bool handle_key(uint32_t key, bool repeat = false)
    {
        switch (key)
        {
          case KEY_ESC:
            if (!repeat)
            {
                finish(nullptr);
            }

            return false;

          case KEY_ENTER:
          case KEY_KPENTER:
          case KEY_SPACE:
            if (!repeat)
            {
                finish(selected_view());
            }

            return false;

          case KEY_TAB:
            // Only reaches us when no binding matched (sticky mode or other modifiers).
            move_selection((wf::get_core().seat->get_keyboard_modifiers() & WLR_MODIFIER_SHIFT) ? -1 : 1);
            return true;

          case KEY_LEFT:
            move_selection(-1);
            return true;

          case KEY_RIGHT:
            move_selection(1);
            return true;

          case KEY_UP:
          case KEY_DOWN:
            if (!layout.tiles.empty())
            {
                select(alttab::vertical_neighbour(layout, selected, (key == KEY_UP) ? -1 : 1));
            }

            return true;

          case KEY_HOME:
            select(0);
            return false;

          case KEY_END:
            select(views.size() - 1);
            return false;

          case KEY_Q:
          case KEY_W:
          case KEY_DELETE:
            if (!repeat && selected_view())
            {
                selected_view()->close();
            }

            return false;

          default:
            return false;
        }
    }

    wf::pointf_t cursor_local()
    {
        auto c  = wf::get_core().get_cursor_position();
        auto og = output->get_layout_geometry();
        return {c.x - og.x, c.y - og.y};
    }

    void handle_pointer_motion(wf::pointf_t, uint32_t) override
    {
        if (!node)
        {
            return;
        }

        auto p = cursor_local();
        if (!pointer_moved)
        {
            // Ignore jitter of a resting hand: only a real move takes over from the keyboard.
            auto start = pointer_start.value_or(p);
            pointer_start = start;
            pointer_moved = std::hypot(p.x - start.x, p.y - start.y) > HOVER_THRESHOLD;
        }

        int i = alttab::tile_at(layout, p);
        if ((i >= 0) && hover_select && pointer_moved)
        {
            select(i);
        }

        auto cr = close_rect();
        bool hover = cr && contains(*cr, p);
        if (hover != close_hover)
        {
            close_hover = hover;
            update_close_button();
            node->damage_all();
        }
    }

    void handle_pointer_axis(const wlr_pointer_axis_event& ev) override
    {
        if (!node || (ev.orientation != WL_POINTER_AXIS_VERTICAL_SCROLL))
        {
            return;
        }

        // One step per wheel notch (or per touchpad scroll distance of one notch).
        scroll_sum += ev.delta;
        while (std::abs(scroll_sum) >= SCROLL_STEP)
        {
            const int dir = (scroll_sum > 0) ? 1 : -1;
            scroll_sum -= dir * SCROLL_STEP;
            move_selection(dir);
        }
    }

    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        if (!active)
        {
            return;
        }

        auto p = cursor_local();
        int i  = node ? alttab::tile_at(layout, p) : -1;
        if (ev.state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            pressed_tile = i;
            if (node && !contains(layout.panel, p))
            {
                finish(nullptr);
            }

            return;
        }

        if ((i < 0) || (i != pressed_tile))
        {
            return;
        }

        if (ev.button == BTN_MIDDLE)
        {
            views[i]->close();
            return;
        }

        if (ev.button != BTN_LEFT)
        {
            return;
        }

        auto cr = close_rect();
        if ((i == selected) && cr && contains(*cr, p))
        {
            views[i]->close();
            return;
        }

        finish(views[i]);
    }
};

DECLARE_WAYFIRE_PLUGIN(wf::per_output_plugin_t<wayfire_alttab>);
