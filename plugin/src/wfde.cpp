/*
 * wfde — compositor side of the wfde desktop shell.
 *
 * The shell (taskbar, start menu, flyouts) is a GTK4 layer-shell client. It
 * talks to Wayfire over the IPC socket. This plugin adds what the stock IPC
 * methods lack:
 *
 *   wfde/set-minimize-hints  {hints: [{id, x, y, width, height}]}
 *       Where each window's taskbar button is (output-local), for minimize
 *       and restore animations.
 *   wfde/activate {id}        Restore, switch workspace, raise and focus.
 *   wfde/toggle {id}          Taskbar click: minimize if focused, else activate.
 *   wfde/minimize {id}        Minimize (with animation).
 *   wfde/show-desktop {output-id?}
 *       Minimize all windows on the current workspace, or restore them.
 *   wfde/trigger {name}       Run the activator bindings that contain the
 *       extension binding "wfde:<name>", e.g. "overview/toggle = <super> KEY_TAB | wfde:taskview".
 *   wfde/exit                 End the session.
 *   wfde/inhibit-idle {enabled: bool}  Inhibit idle until this client disconnects.
 *   wfde/configure-outputs {action: apply|check|keep|revert, outputs?: [...]}
 *       Verified native display preview, reverted on disconnect or after 20 seconds.
 *
 * Bindings for shell actions (start menu, quick settings, ...) are sent to
 * the shell as the IPC event "wfde-action#" {action: "<name>"}.
 */

#include <wayfire/plugin.hpp>
#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/seat.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/view-helpers.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/workspace-set.hpp>
#include <wayfire/bindings-repository.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/option-wrapper.hpp>
#include <wayfire/plugins/common/shared-core-data.hpp>
#include <wayfire/plugins/ipc/ipc-method-repository.hpp>
#include <wayfire/plugins/ipc/ipc-helpers.hpp>

#include "output-config.hpp"
#include <wayfire/util.hpp>
#include <wayfire/debug.hpp>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

/* Same type as in ipc-rules-common.hpp, which can't be included from outside
 * the Wayfire tree (it needs Wayfire's config.h). Signals match by type. */
namespace wf::ipc_rules::detail
{
struct custom_event_signal_t
{
    wf::json_t data;
};
}

namespace
{
/* Send a custom event to IPC clients watching it (needs the ipc-rules plugin). */
void send_ipc_event(wf::json_t data, const std::string& name)
{
    static wf::shared_data::ref_ptr_t<wf::ipc::method_repository_t> repo;
    data["event"] = name;
    wf::ipc_rules::detail::custom_event_signal_t ev;
    ev.data = std::move(data);
    repo->emit(&ev);
}

const char *EXT_PREFIX = "wfde:";

/* Shell actions that get a configurable activator binding. */
const std::vector<std::string> SHELL_ACTIONS = {
    "start_menu", "quick_settings", "notification_center", "settings", "run", "lock", "power_menu",
};
}

class wfde_plugin_t : public wf::plugin_interface_t
{
    wf::shared_data::ref_ptr_t<wf::ipc::method_repository_t> repo;

    struct shell_action_t
    {
        std::string name;
        wf::option_wrapper_t<wf::activatorbinding_t> binding;
        wf::activator_callback callback;
    };

    std::vector<std::unique_ptr<shell_action_t>> actions;

    wf::option_wrapper_t<wf::activatorbinding_t> show_desktop_binding{"wfde/show_desktop"};

    /* Per output: the windows show-desktop minimized, by view id. */
    std::map<wf::output_t*, std::set<uint32_t>> desktop_shown;
    bool toggling = false;
    std::map<wf::ipc::client_interface_t*, std::unique_ptr<wf::idle_inhibitor_t>> idle_inhibitors;
    wf::signal::connection_t<wf::ipc::client_disconnected_signal> on_client_disconnected =
        [this] (wf::ipc::client_disconnected_signal *ev)
    {
        idle_inhibitors.erase(ev->client);
        if (display_client == ev->client) revert_display();
    };
    wf::ipc::method_callback_full inhibit_idle = [this] (const wf::json_t& data,
        wf::ipc::client_interface_t *client)
    {
        if (!client || !data.is_object() || !data.has_member("enabled") || !data["enabled"].is_bool())
        {
            throw wf::ipc::ipc_method_exception_t("enabled must be a boolean on a client connection");
        }

        if (data["enabled"].as_bool())
        {
            if (!idle_inhibitors.count(client))
            {
                // shortcut: Wayfire can recreate idle timers on config/hotplug; revisit when upstream handles this.
                idle_inhibitors[client] = std::make_unique<wf::idle_inhibitor_t>();
            }
        } else
        {
            idle_inhibitors.erase(client);
        }

        return wf::ipc::json_ok();
    };

    wfde::output_transaction display_transaction;
    wf::ipc::client_interface_t *display_client = nullptr;
    wf::wl_timer<false> display_timer;

    void revert_display()
    {
        display_timer.disconnect();
        display_client = nullptr;
        try
        {
            if (display_transaction.previous) display_transaction.revert();
        } catch (const std::exception& error)
        {
            LOGE("wfde: ", error.what());
        }
    }

    wf::ipc::method_callback_full configure_outputs = [this] (const wf::json_t& data,
        wf::ipc::client_interface_t *client)
    {
        try
        {
            if (!client || !data.is_object() || !data.has_member("action") || !data["action"].is_string())
                throw std::runtime_error("Missing display action");
            const auto action = data["action"].as_string();
            if (display_client && display_client != client)
                throw std::runtime_error("Another client is confirming display settings");
            if (action == "apply")
            {
                if (!data.has_member("outputs") || !data["outputs"].is_array())
                    throw std::runtime_error("Missing outputs array");
                std::vector<wfde::output_request> requests;
                for (size_t i = 0; i < data["outputs"].size(); ++i)
                {
                    const auto item = data["outputs"][i];
                    const std::set<std::string> fields = {"name", "enabled", "vrr", "width", "height",
                        "refresh", "x", "y", "transform", "scale"};
                    if (!item.is_object() || item.get_member_names().size() != fields.size())
                        throw std::runtime_error("Invalid output settings");
                    for (const auto& field : fields)
                        if (!item.has_member(field)) throw std::runtime_error("Missing output field: " + field);
                    if (!item["name"].is_string() || !item["enabled"].is_bool() || !item["vrr"].is_bool())
                        throw std::runtime_error("Invalid output name, enabled or vrr");
                    for (auto field : {"width", "height", "refresh", "x", "y", "transform"})
                        if (!item[field].is_int()) throw std::runtime_error(std::string("Invalid integer: ") + field);
                    if (!item["scale"].is_double() && !item["scale"].is_int())
                        throw std::runtime_error("Invalid scale");
                    requests.push_back({item["name"].as_string(), item["enabled"].as_bool(), item["vrr"].as_bool(),
                        item["width"].as_int(), item["height"].as_int(), item["refresh"].as_int(),
                        item["x"].as_int(), item["y"].as_int(), item["transform"].as_int(),
                        item["scale"].is_double() ? item["scale"].as_double() : double(item["scale"].as_int())});
                }

                display_transaction.begin(requests);
                display_client = client;
                // A stalled/crashed settings client must not strand the user on an unusable mode.
                display_timer.set_timeout(20000, [this] () { revert_display(); });
            } else if (action == "keep" || action == "revert" || action == "check")
            {
                if (action == "keep") display_transaction.keep();
                else if (action == "check") display_transaction.check();
                else display_transaction.revert();
                if (action != "check")
                {
                    display_timer.disconnect();
                    display_client = nullptr;
                }
            } else
            {
                throw std::runtime_error("Unknown display action");
            }

            return wf::ipc::json_ok();
        } catch (const std::exception& error)
        {
            if (!display_transaction.previous)
            {
                display_timer.disconnect();
                display_client = nullptr;
            }

            return wf::ipc::json_error(error.what());
        }
    };

  public:
    void init() override
    {
        wf::get_core().connect(&on_parse_extension);

        for (auto& name : SHELL_ACTIONS)
        {
            auto action = std::make_unique<shell_action_t>();
            action->name = name;
            action->binding.load_option("wfde/" + name);
            auto *raw = action.get();
            action->callback = [raw] (const wf::activator_data_t&)
            {
                wf::json_t ev;
                ev["action"] = raw->name;
                send_ipc_event(ev, "wfde-action#");
                return true;
            };
            wf::get_core().bindings->add_activator(action->binding, &action->callback);
            actions.push_back(std::move(action));
        }

        wf::get_core().bindings->add_activator(show_desktop_binding, &on_show_desktop_binding);
        wf::get_core().connect(&on_view_focused);

        repo->register_method("wfde/set-minimize-hints", set_minimize_hints);
        repo->register_method("wfde/activate", activate);
        repo->register_method("wfde/toggle", toggle);
        repo->register_method("wfde/minimize", minimize);
        repo->register_method("wfde/show-desktop", show_desktop);
        repo->register_method("wfde/trigger", trigger);
        repo->register_method("wfde/exit", exit_session);
        repo->connect(&on_client_disconnected);
        repo->register_method("wfde/inhibit-idle", inhibit_idle);
        display_transaction.current = [] { return wf::get_core().output_layout->get_current_configuration(); };
        display_transaction.apply = [] (const wfde::configuration& config)
        { return wf::get_core().output_layout->apply_configuration(config); };
        repo->register_method("wfde/configure-outputs", configure_outputs);
    }

    void fini() override
    {
        for (auto& action : actions)
        {
            wf::get_core().bindings->rem_binding(&action->callback);
        }

        wf::get_core().bindings->rem_binding(&on_show_desktop_binding);
        repo->unregister_method("wfde/set-minimize-hints");
        repo->unregister_method("wfde/activate");
        repo->unregister_method("wfde/toggle");
        repo->unregister_method("wfde/minimize");
        repo->unregister_method("wfde/show-desktop");
        repo->unregister_method("wfde/trigger");
        repo->unregister_method("wfde/exit");
        repo->unregister_method("wfde/inhibit-idle");
        repo->unregister_method("wfde/configure-outputs");
        revert_display();
        on_client_disconnected.disconnect();
        for (auto& [client, inhibitor] : idle_inhibitors)
        {
            wf::json_t event;
            event["error"] = "wfde plugin unloaded";
            client->send_json(event);
        }

        idle_inhibitors.clear();
    }

  private:
    /* "wfde:<name>" inside any activator option becomes a trigger target. */
    wf::signal::connection_t<wf::parse_activator_extension_signal> on_parse_extension =
        [] (wf::parse_activator_extension_signal *ev)
    {
        if (ev->extension_binding.rfind(EXT_PREFIX, 0) == 0)
        {
            ev->tag = ev->extension_binding.substr(std::string(EXT_PREFIX).size());
        }
    };

    static wayfire_toplevel_view toplevel_by_id(const wf::json_t& data)
    {
        auto view = wf::ipc::find_view_by_id(wf::ipc::json_get_view_id(data));
        auto toplevel = wf::toplevel_cast(view);
        if (!toplevel)
        {
            throw wf::ipc::ipc_method_exception_t("no toplevel view with that id");
        }

        return toplevel;
    }

    static void do_activate(wayfire_toplevel_view view)
    {
        if (view->minimized)
        {
            wf::get_core().default_wm->minimize_request(view, false);
        }

        wf::get_core().default_wm->focus_request(view);
    }

    wf::ipc::method_callback set_minimize_hints = [] (const wf::json_t& data)
    {
        if (!data.has_member("hints") || !data["hints"].is_array())
        {
            return wf::ipc::json_error("missing hints array");
        }

        const auto& hints = data["hints"];
        for (size_t i = 0; i < hints.size(); i++)
        {
            const auto& h = hints[i];
            if (!h.has_member("id"))
            {
                continue;
            }

            auto view = wf::toplevel_cast(wf::ipc::find_view_by_id(h["id"].as_uint()));
            if (!view)
            {
                continue;
            }

            wlr_box box{h["x"].as_int(), h["y"].as_int(), h["width"].as_int(), h["height"].as_int()};
            view->set_minimize_hint(box);
        }

        return wf::ipc::json_ok();
    };

    wf::ipc::method_callback activate = [] (const wf::json_t& data)
    {
        do_activate(toplevel_by_id(data));
        return wf::ipc::json_ok();
    };

    wf::ipc::method_callback toggle = [] (const wf::json_t& data)
    {
        auto view = toplevel_by_id(data);
        auto active = wf::get_core().seat->get_active_view();
        if (!view->minimized && (view == active) && view->activated)
        {
            wf::get_core().default_wm->minimize_request(view, true);
        } else
        {
            do_activate(view);
        }

        return wf::ipc::json_ok();
    };

    wf::ipc::method_callback minimize = [] (const wf::json_t& data)
    {
        auto view = toplevel_by_id(data);
        bool state = data.has_member("state") ? data["state"].as_bool() : true;
        wf::get_core().default_wm->minimize_request(view, state);
        return wf::ipc::json_ok();
    };

    void toggle_show_desktop(wf::output_t *output)
    {
        if (!output)
        {
            return;
        }

        auto views = output->wset()->get_views(
            wf::WSET_MAPPED_ONLY | wf::WSET_CURRENT_WORKSPACE | wf::WSET_EXCLUDE_MINIMIZED);
        std::vector<wayfire_toplevel_view> to_minimize;
        for (auto& v : views)
        {
            if (v->role == wf::VIEW_ROLE_TOPLEVEL)
            {
                to_minimize.push_back(v);
            }
        }

        auto& shown = desktop_shown[output];
        toggling = true;
        if (!to_minimize.empty())
        {
            shown.clear();
            for (auto& v : to_minimize)
            {
                shown.insert(v->get_id());
            }

            for (auto& v : to_minimize)
            {
                wf::get_core().default_wm->minimize_request(v, true);
            }

            toggling = false;
            return;
        }

        /* Nothing visible: bring back what we minimized, bottom to top. */
        auto ids = shown;
        shown.clear();
        auto all = output->wset()->get_views(wf::WSET_MAPPED_ONLY);
        for (auto& v : all)
        {
            if (ids.count(v->get_id()) && v->minimized)
            {
                wf::get_core().default_wm->minimize_request(v, false);
            }
        }

        toggling = false;
    }

    wf::activator_callback on_show_desktop_binding = [=] (const wf::activator_data_t&)
    {
        toggle_show_desktop(wf::get_core().seat->get_active_output());
        return true;
    };

    /* Focusing a window ends the show-desktop state, like on Windows. */
    wf::signal::connection_t<wf::keyboard_focus_changed_signal> on_view_focused =
        [=] (wf::keyboard_focus_changed_signal *ev)
    {
        auto view = wf::toplevel_cast(wf::node_to_view(ev->new_focus));
        if (!toggling && view && view->get_output())
        {
            desktop_shown.erase(view->get_output());
        }
    };

    wf::ipc::method_callback show_desktop = [=] (const wf::json_t& data)
    {
        wf::output_t *output = wf::get_core().seat->get_active_output();
        if (data.has_member("output-id"))
        {
            output = wf::ipc::find_output_by_id(data["output-id"].as_int());
        }

        toggle_show_desktop(output);
        return wf::ipc::json_ok();
    };

    wf::ipc::method_callback trigger = [] (const wf::json_t& data)
    {
        if (!data.has_member("name") || !data["name"].is_string())
        {
            return wf::ipc::json_error("missing name");
        }

        std::string name = data["name"].as_string();
        wf::activator_data_t ad;
        ad.source = wf::activator_source_t::PLUGIN;
        bool handled = wf::get_core().bindings->handle_extension<std::string>(name, ad);
        wf::json_t r = wf::ipc::json_ok();
        r["handled"] = handled;
        return r;
    };

    wf::ipc::method_callback exit_session = [] (const wf::json_t&)
    {
        wf::get_core().shutdown();
        return wf::ipc::json_ok();
    };
};

DECLARE_WAYFIRE_PLUGIN(wfde_plugin_t);
