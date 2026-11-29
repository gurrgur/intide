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
 *   wfde/stall-profile {action: start|stop|status, path?, threshold_ms?, period_us?}
 *       Log main-thread stalls with stacks (stall-profiler.hpp). WFDE_STALL_PROFILE=<path>
 *       starts it with the plugin (WFDE_STALL_MS: threshold, default 8).
 *
 * Bindings for shell actions (start menu, quick settings, ...) are sent to
 * the shell as the IPC event "wfde-action#" {action: "<name>"}.
 */

#include <wayfire/plugin.hpp>
#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/output-layout.hpp>
#include <wayfire/render-manager.hpp>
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
#include "flyout-panels.hpp"
#include "restore-size.hpp"
#include "stall-profiler.hpp"
#include "event-trace.hpp"
#include "task-preview.hpp"
#include "view-picker.hpp"
#include "../common/text-warmup.hpp"
#include <wayfire/util.hpp>
#include <wayfire/debug.hpp>

#include <gio/gdesktopappinfo.h>
#include <map>
#include <fstream>
#include <cstdlib>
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
        if (preview_client == ev->client) close_preview();
        preview_generations.erase(ev->client);
        if (display_client == ev->client) revert_display();
        if (picker_client == ev->client) picker.cancel();
    };

    /* wfde/pick-view {action: start|cancel, token}: the result arrives as a
     * "wfde-pick#" event with the same token. The pick ends with its connection. */
    wfde::view_picker picker;
    wf::ipc::client_interface_t *picker_client = nullptr;
    wf::ipc::method_callback_full pick_view = [this] (const wf::json_t& data,
        wf::ipc::client_interface_t *client)
    {
        if (!client || !data.is_object() || !data.has_member("action") || !data["action"].is_string())
            return wf::ipc::json_error("Missing pick action");
        const auto action = data["action"].as_string();
        if (action == "cancel")
        {
            if (picker_client == client) picker.cancel();
            return wf::ipc::json_ok();
        }
        if (action != "start" || !data.has_member("token") || !data["token"].is_int())
            return wf::ipc::json_error("Invalid pick request");
        const int token = data["token"].as_int();
        try
        {
            picker.start([this, token] (const wfde::picked_view& picked)
            {
                picker_client = nullptr;
                wf::json_t ev;
                ev["token"] = token;
                ev["cancelled"] = picked.cancelled;
                if (!picked.cancelled)
                {
                    ev["id"] = (int)picked.id;
                    ev["app-id"] = picked.app_id;
                    ev["title"] = picked.title;
                }
                send_ipc_event(ev, "wfde-pick#");
            });
        } catch (const std::exception& error)
        {
            return wf::ipc::json_error(error.what());
        }
        picker_client = client;
        return wf::ipc::json_ok();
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

    wf::ipc::method_callback list_outputs = [] (const wf::json_t&)
    {
        static const char *transforms[] = {"normal", "90", "180", "270", "flipped",
            "flipped-90", "flipped-180", "flipped-270"};
        auto outputs = wf::json_t::array();
        auto& layout = wf::get_core().output_layout;
        for (const auto& [output, state] : layout->get_current_configuration())
        {
            if (output->non_desktop) continue;
            wf::json_t item, position, physical;
            item["name"] = output->name ? output->name : "";
            item["description"] = output->description ? output->description : "";
            item["make"] = output->make ? output->make : "";
            item["model"] = output->model ? output->model : "";
            item["enabled"] = output->enabled;
            item["scale"] = double(output->scale);
            item["transform"] = transforms[std::clamp(int(output->transform), 0, 7)];
            item["adaptive_sync"] = output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
            item["vrr_available"] = output->adaptive_sync_supported;
            item["hdr"] = state.hdr;
            item["hdr_available"] = wfde::hdr_supported(output);
            item["depth"] = state.depth;
            if (auto logical = layout->find_output(output))
            {
                auto box = logical->get_layout_geometry();
                position["x"] = int(box.x);
                position["y"] = int(box.y);
            } else
            {
                position["x"] = 0;
                position["y"] = 0;
            }
            item["position"] = position;
            physical["width"] = output->phys_width;
            physical["height"] = output->phys_height;
            item["physical_size"] = physical;
            auto modes = wf::json_t::array();
            auto add_mode = [&] (int width, int height, int refresh, bool current, bool preferred)
            {
                wf::json_t mode;
                mode["width"] = width;
                mode["height"] = height;
                mode["refresh"] = refresh / 1000.0;
                mode["current"] = current;
                mode["preferred"] = preferred;
                modes.append(mode);
            };
            wlr_output_mode *mode;
            wl_list_for_each(mode, &output->modes, link)
                add_mode(mode->width, mode->height, mode->refresh, mode == output->current_mode,
                    mode->preferred);
            // Nested outputs and custom modes may have no advertised current mode.
            if (output->enabled && !output->current_mode)
                add_mode(output->width, output->height, output->refresh, true, false);
            item["modes"] = modes;
            outputs.append(item);
        }
        auto reply = wf::ipc::json_ok();
        reply["outputs"] = outputs;
        return reply;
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

    static std::vector<wfde::output_request> parse_output_requests(const wf::json_t& outputs)
    {
        if (!outputs.is_array()) throw std::runtime_error("Missing outputs array");
        std::vector<wfde::output_request> requests;
        for (size_t i = 0; i < outputs.size(); ++i)
        {
            const auto item = outputs[i];
            const std::set<std::string> fields = {"name", "enabled", "vrr", "width", "height",
                "refresh", "x", "y", "transform", "scale"};
            // hdr is optional: display profiles saved before it existed keep
            // whatever the output already has.
            const bool has_hdr = item.is_object() && item.has_member("hdr");
            if (!item.is_object() || item.get_member_names().size() != fields.size() + (has_hdr ? 1 : 0))
                throw std::runtime_error("Invalid output settings");
            for (const auto& field : fields)
                if (!item.has_member(field)) throw std::runtime_error("Missing output field: " + field);
            if (!item["name"].is_string() || !item["enabled"].is_bool() || !item["vrr"].is_bool() ||
                (has_hdr && !item["hdr"].is_bool()))
                throw std::runtime_error("Invalid output name, enabled, vrr or hdr");
            for (auto field : {"width", "height", "refresh", "x", "y", "transform"})
                if (!item[field].is_int()) throw std::runtime_error(std::string("Invalid integer: ") + field);
            if (!item["scale"].is_double() && !item["scale"].is_int())
                throw std::runtime_error("Invalid scale");
            requests.push_back({item["name"].as_string(), item["enabled"].as_bool(), item["vrr"].as_bool(),
                has_hdr ? std::optional<bool>(item["hdr"].as_bool()) : std::nullopt,
                item["width"].as_int(), item["height"].as_int(), item["refresh"].as_int(),
                item["x"].as_int(), item["y"].as_int(), item["transform"].as_int(),
                item["scale"].is_double() ? item["scale"].as_double() : double(item["scale"].as_int())});
        }
        return requests;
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
                display_transaction.begin(parse_output_requests(data["outputs"]));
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

    std::shared_ptr<wfde::preview_node> preview;
    wf::ipc::client_interface_t *preview_client = nullptr;
    std::map<wf::ipc::client_interface_t*, int> preview_generations;
    wf::wl_timer<false> preview_timer;
    bool preview_hovered = false;
    wf::geometry_t preview_anchor{};
    std::vector<wf::geometry_t> preview_tasks;
    wf::plugin_activation_data_t preview_activation{
        .name = "wfde-task-preview",
        .capabilities = wf::CAPABILITY_MANAGE_DESKTOP,
        .cancel = [this] () { close_preview(); },
    };
    /* The popup animates from its output's frame hook, so it steps once per frame at that
     * output's refresh rate (a fixed timer capped it at ~60 fps on 120 Hz monitors). */
    wf::effect_hook_t preview_frame = [this] () { animate_preview(); };
    wf::output_t *preview_frame_output = nullptr;
    void stop_preview_frames()
    {
        if (preview_frame_output) preview_frame_output->render->rem_effect(&preview_frame);
        preview_frame_output = nullptr;
    }
    void animate_preview()
    {
        if (!preview) { stop_preview_frames(); return; }
        if (preview->output->is_inhibited()) { close_preview(); return; }
        if (preview->animate())
        {
            if (preview_frame_output != preview->output)
            {
                stop_preview_frames();
                preview_frame_output = preview->output;
                preview_frame_output->render->add_effect(&preview_frame, wf::OUTPUT_EFFECT_PRE);
            }
            preview->output->render->schedule_redraw();
        } else
        {
            stop_preview_frames();
            if (preview->closing) close_preview();
        }
    }
    void close_preview(bool animated = false)
    {
        preview_timer.disconnect();
        if (animated && preview && preview->closing) return;
        if (animated && preview && preview->animations)
        {
            preview_hovered = false;
            preview->begin_close();
            animate_preview();
            return;
        }
        stop_preview_frames();
        preview_client = nullptr;
        preview_tasks.clear();
        preview_hovered = false;
        if (!preview) return;
        auto output = preview->output;
        preview->dismiss();
        wf::scene::remove_child(preview);
        preview.reset();
        output->deactivate_plugin(&preview_activation);
    }
    /* Grace period after the pointer leaves the taskbar button and the popup: long enough to
     * reach the cards on a diagonal, and longer than the shell's switch delay
     * (PreviewManager.SWITCH_DELAY), so crossing a neighbouring button does not close it. */
    static constexpr int PREVIEW_LEAVE_GRACE_MS = 400;
    void leave_preview()
    {
        preview_timer.set_timeout(PREVIEW_LEAVE_GRACE_MS, [this] () { if (!preview_hovered) close_preview(true); });
    }
    wf::signal::connection_t<wf::output_pre_remove_signal> preview_output_removed = [this] (auto *ev)
    { if (preview && preview->output == ev->output) close_preview(); };
    wf::signal::connection_t<wf::output_layout_configuration_changed_signal> preview_layout_changed =
        [this] (auto*) { close_preview(); };
    wf::signal::connection_t<wf::view_unmapped_signal> preview_view_unmapped = [this] (auto *ev)
    {
        if (!preview) return;
        auto it = std::find(preview->views.begin(), preview->views.end(), ev->view);
        if (it == preview->views.end()) return;
        if (preview->closing || preview->views.size() == 1) close_preview();
        else preview->remove_view(it - preview->views.begin());
    };
    wf::signal::connection_t<wf::input_event_signal<wlr_keyboard_key_event>> preview_key =
        [this] (auto*) { close_preview(true); };
    wf::signal::connection_t<wf::input_event_signal<wlr_pointer_button_event>> preview_click =
        [this] (auto*)
    {
        if (!preview || preview_hovered) return;
        auto p = wf::get_core().get_cursor_position();
        auto g = preview->output->get_layout_geometry();
        // Observe only: taskbutton input must still reach the shell, even for another group.
        for (const auto& r : preview_tasks)
            if (p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height) return;
        if (p.x >= g.x + preview_anchor.x && p.x < g.x + preview_anchor.x + preview_anchor.width &&
            p.y >= g.y + preview_anchor.y && p.y < g.y + preview_anchor.y + preview_anchor.height) return;
        close_preview(true);
    };
    wf::ipc::method_callback_full task_preview = [this] (const wf::json_t& data,
        wf::ipc::client_interface_t *client)
    {
        try
        {
            if (!client || !data.is_object() || !data.has_member("generation") ||
                !data["generation"].is_int() || data["generation"].as_int() <= 0 ||
                !data.has_member("action") || !data["action"].is_string())
                throw std::runtime_error("Invalid preview request");
            int generation = data["generation"].as_int();
            if (generation <= preview_generations[client]) return wf::ipc::json_error("Stale preview request");
            preview_generations[client] = generation;
            auto action = data["action"].as_string();
            if (action == "scroll")
            {
                // Scroll the cards of the owner's open preview by delta logical pixels.
                if (!data.has_member("delta") || !(data["delta"].is_double() || data["delta"].is_int()))
                    throw std::runtime_error("Invalid preview scroll");
                auto reply = wf::ipc::json_ok();
                reply["visible"] = bool(preview && preview_client == client && !preview->closing);
                if (preview && preview_client == client)
                {
                    preview->scroll_by(data["delta"].is_int() ? data["delta"].as_int() : data["delta"].as_double());
                    reply["scroll"] = preview->scroll;
                    reply["max-scroll"] = preview->max_scroll();
                }
                return reply;
            }
            if (action == "hide" || action == "leave" || action == "dismiss")
            {
                if (preview_client == client)
                {
                    if (action == "leave") leave_preview();
                    else close_preview(action == "dismiss");
                }
                return wf::ipc::json_ok();
            }
            if ((action != "show" && action != "toggle" && action != "retarget") || !data.has_member("output") || !data["output"].is_string() ||
                !data.has_member("ids") || !data["ids"].is_array() ||
                data["ids"].size() < 1 || data["ids"].size() > 64 ||
                !data.has_member("anchor") || !data["anchor"].is_object())
                throw std::runtime_error("Invalid preview group");
            wf::output_t *output = nullptr;
            for (auto candidate : wf::get_core().output_layout->get_outputs())
                if (candidate->handle->name == data["output"].as_string()) output = candidate;
            if (!output || output->is_inhibited()) throw std::runtime_error("Output unavailable");
            auto a = data["anchor"];
            for (auto key : {"x", "y", "width", "height"})
                if (!a.has_member(key) || !a[key].is_int()) throw std::runtime_error("Invalid anchor");
            wf::geometry_t anchor{double(a["x"].as_int()), double(a["y"].as_int()),
                double(a["width"].as_int()), double(a["height"].as_int())};
            auto g = output->get_layout_geometry();
            if (anchor.x < 0 || anchor.y < 80 || anchor.width < 1 || anchor.height < 1 ||
                anchor.x + anchor.width > g.width || anchor.y + anchor.height > g.height || g.width < 100)
                throw std::runtime_error("Anchor outside output");
            std::vector<wf::geometry_t> tasks;
            if (data.has_member("tasks"))
            {
                if (!data["tasks"].is_array() || data["tasks"].size() > 1024)
                    throw std::runtime_error("Invalid task anchors");
                for (size_t i = 0; i < data["tasks"].size(); ++i)
                {
                    auto item = data["tasks"][i];
                    if (!item.is_object() || !item.has_member("output") || !item["output"].is_string())
                        throw std::runtime_error("Invalid task output");
                    wf::output_t *target = nullptr;
                    for (auto candidate : wf::get_core().output_layout->get_outputs())
                        if (candidate->handle->name == item["output"].as_string()) target = candidate;
                    if (!target || target->is_inhibited()) throw std::runtime_error("Task output unavailable");
                    for (auto key : {"x", "y", "width", "height"})
                        if (!item.has_member(key) || !item[key].is_int()) throw std::runtime_error("Invalid task anchor");
                    auto bounds = target->get_layout_geometry();
                    double x = item["x"].as_int(), y = item["y"].as_int();
                    double width = item["width"].as_int(), height = item["height"].as_int();
                    if (x < 0 || y < 80 || width < 1 || height < 1 ||
                        x + width > bounds.width || y + height > bounds.height)
                        throw std::runtime_error("Task anchor outside output");
                    tasks.push_back({bounds.x + x, bounds.y + y, width, height});
                }
            }
            std::vector<wayfire_toplevel_view> views;
            std::set<uint32_t> ids;
            for (size_t i = 0; i < data["ids"].size(); ++i)
            {
                auto id = data["ids"][i];
                if (!id.is_int() || id.as_int() <= 0 || !ids.insert(id.as_int()).second)
                    throw std::runtime_error("Invalid preview id");
                auto view = wf::toplevel_cast(wf::ipc::find_view_by_id(id.as_int()));
                if (!view || !view->is_mapped() || view->role != wf::VIEW_ROLE_TOPLEVEL || view->parent ||
                    !view->get_output() || !view->get_wset()) throw std::runtime_error("Window unavailable");
                views.push_back(view);
            }
            for (auto field : {"dark", "animations"})
                if (data.has_member(field) && !data[field].is_bool())
                    throw std::runtime_error("Invalid preview appearance");
            bool dark = data.has_member("dark") ? data["dark"].as_bool() : true;
            bool animations = data.has_member("animations") ? data["animations"].as_bool() : false;
            std::string font = "Sans 10";
            if (data.has_member("font"))
            {
                if (!data["font"].is_string()) throw std::runtime_error("Invalid preview font");
                font = data["font"].as_string();
                if (font.empty() || font.size() > 512 || font.find('\0') != std::string::npos ||
                    !g_utf8_validate(font.c_str(), font.size(), nullptr))
                    throw std::runtime_error("Invalid preview font");
            }
            if (action == "retarget" && (!preview || preview_client != client))
            {
                auto reply = wf::ipc::json_ok();
                reply["visible"] = false;
                return reply;
            }
            if (action == "toggle" && preview && !preview->closing && preview_client == client &&
                preview->output == output && preview->views == views &&
                preview_anchor.x == anchor.x && preview_anchor.y == anchor.y &&
                preview_anchor.width == anchor.width && preview_anchor.height == anchor.height)
            {
                close_preview();
                return wf::ipc::json_ok();
            }
            if (preview && preview_client == client && preview->output == output)
            {
                preview_timer.disconnect();
                stop_preview_frames();
                preview_anchor = anchor;
                preview_tasks = std::move(tasks);
                preview->retarget(anchor, std::move(views), dark, animations, font);
                animate_preview();
                auto p = wf::get_core().get_cursor_position();
                auto g = output->get_layout_geometry();
                preview_hovered = bool(preview->find_node_at(p));
                if (!preview_hovered &&
                    (p.x < g.x + anchor.x || p.x >= g.x + anchor.x + anchor.width ||
                     p.y < g.y + anchor.y || p.y >= g.y + anchor.y + anchor.height))
                    leave_preview();
                else preview_timer.disconnect();
                auto reply = wf::ipc::json_ok();
                reply["reused"] = true;
                return reply;
            }
            close_preview();
            if (!output->activate_plugin(&preview_activation)) throw std::runtime_error("Preview inhibited");
            preview_client = client;
            preview_tasks = std::move(tasks);
            preview_anchor = anchor;
            preview = std::make_shared<wfde::preview_node>(output, anchor, std::move(views), dark, animations, font);
            preview->hover = [this] (bool inside)
            {
                preview_hovered = inside;
                if (inside) preview_timer.disconnect();
                else
                {
                    auto p = wf::get_core().get_cursor_position();
                    auto g = preview->output->get_layout_geometry();
                    if (p.x < g.x + preview_anchor.x || p.x >= g.x + preview_anchor.x + preview_anchor.width ||
                        p.y < g.y + preview_anchor.y || p.y >= g.y + preview_anchor.y + preview_anchor.height)
                        leave_preview();
                }
            };
            preview->action = [this] (int index, bool close)
            {
                if (!preview || preview->closing || preview->output->is_inhibited()) { close_preview(); return; }
                if (index < 0 || size_t(index) >= preview->views.size()) return;
                auto view = preview->views[index];
                // Re-resolve identity: never act on a stale/unmapped card or a newly inhibited output.
                if (wf::ipc::find_view_by_id(view->get_id()) != view || !view->is_mapped() ||
                    view->role != wf::VIEW_ROLE_TOPLEVEL || view->parent || !view->get_output() ||
                    !view->get_wset() || view->get_output()->is_inhibited()) return;
                if (close) view->close(); // Same request as window-rules/close-view; no force-kill or activation.
                else { close_preview(true); do_activate(view); }
            };
            wf::scene::add_front(wf::get_core().scene()->layers[int(wf::scene::layer::OVERLAY)], preview);
            animate_preview();
            return wf::ipc::json_ok();
        } catch (const std::exception& error)
        {
            if (preview_client == client) close_preview();
            return wf::ipc::json_error(error.what());
        }
    };

    /* A saved mode whose first advertised variant the hardware rejects (see
     * prefer_working_mode) failed at login or hotplug: retry with a working variant. */
    void retry_saved_modes()
    {
        if (display_transaction.previous) return;
        auto& layout = wf::get_core().output_layout;
        auto desired = layout->get_current_configuration();
        bool reordered = false;
        for (const auto& [output, state] : desired)
        {
            if (state.source == wf::OUTPUT_IMAGE_SOURCE_SELF && !state.uses_custom_mode)
            {
                reordered |= wfde::prefer_working_mode(output, state.mode.width, state.mode.height,
                    state.mode.refresh, wfde::hardware_accepts_mode);
            }
        }
        if (!reordered || wfde::hardware_matches(desired)) return;
        // Wayfire skips the modeset when its cached mode already equals the request.
        layout->apply_configuration(wfde::observed_configuration(desired));
        if (layout->apply_configuration(desired) && wfde::hardware_matches(desired))
            LOGI("wfde: applied saved display mode using an alternative mode variant");
        else
            LOGE("wfde: saved display mode was rejected by the hardware");
    }

    /* Never leave the session without a display: see wfde::fallback_output. The
     * saved profile is not changed, so it applies again when its displays return. */
    void ensure_display_enabled()
    {
        if (display_transaction.previous) return;
        auto& layout = wf::get_core().output_layout;
        auto config = layout->get_current_configuration();
        auto output = wfde::fallback_output(config);
        if (!output) return;
        auto& state = config[output];
        state.source = wf::OUTPUT_IMAGE_SOURCE_SELF;
        if (auto mode = wlr_output_preferred_mode(output))
        {
            state.mode = *mode;
            state.uses_custom_mode = false;
        } else if (!wl_list_empty(&output->modes))
        {
            wlr_output_mode *first = wl_container_of(output->modes.next, first, link);
            state.mode = *first;
            state.uses_custom_mode = false;
        } else // headless/nested outputs have no mode list
        {
            state.mode.width = output->width > 0 ? output->width : 1280;
            state.mode.height = output->height > 0 ? output->height : 720;
            state.mode.refresh = output->refresh > 0 ? output->refresh : 60000;
            state.uses_custom_mode = true;
        }
        state.position = wf::output_config::position_t{};
        if (state.scale <= 0) state.scale = 1;
        if (layout->apply_configuration(config) && output->enabled)
            LOGI("wfde: all displays were off; turned on ", output->name);
        else
            LOGE("wfde: all displays are off and ", output->name, " could not be turned on");
    }

    std::set<std::string> last_topology;

    void restore_output_profile()
    {
        if (display_transaction.previous) return;
        std::set<std::string> connected;
        for (const auto& [output, state] : wf::get_core().output_layout->get_current_configuration())
            if (!output->non_desktop) connected.insert(output->name);
        if (connected == last_topology) return;
        last_topology = connected;
        const char *path = std::getenv("WAYFIRE_CONFIG_FILE");
        if (!path || connected.empty()) return;
        std::ifstream file(std::string(path) + ".outputs.json", std::ios::binary | std::ios::ate);
        if (!file) return;
        try
        {
            auto size = file.tellg();
            if (size < 0 || size > 1024 * 1024) throw std::runtime_error("Display profile file too large");
            std::string text(size, '\0');
            file.seekg(0);
            if (!file.read(text.data(), size)) throw std::runtime_error("Cannot read display profiles");
            wf::json_t profiles;
            if (wf::json_t::parse_string(text, profiles) || !profiles.is_array())
                throw std::runtime_error("Invalid display profiles");
            for (size_t i = 0; i < profiles.size(); ++i)
            {
                auto requests = parse_output_requests(profiles[i]);
                std::set<std::string> names;
                for (const auto& request : requests) names.insert(request.name);
                if (names != connected) continue;
                // Reuse native validation and verified rollback, not output-management conversion.
                wfde::output_transaction restore;
                restore.current = display_transaction.current;
                restore.apply = display_transaction.apply;
                restore.test_mode = display_transaction.test_mode;
                restore.begin(requests);
                restore.keep();
                LOGI("wfde: restored confirmed layout for connected displays");
                break;
            }
        } catch (const std::exception& error)
        {
            LOGE("wfde: cannot restore display profile: ", error.what());
        }
    }

    void check_outputs()
    {
        restore_output_profile();
        retry_saved_modes();
        ensure_display_enabled();
    }

    wf::wl_idle_call idle_check_outputs;
    void schedule_output_check()
    {
        idle_check_outputs.run_once([this] { check_outputs(); });
    }

    wf::signal::connection_t<wf::output_added_signal> check_on_output_added = [this] (auto)
    { schedule_output_check(); };
    wf::signal::connection_t<wf::output_removed_signal> check_on_output_removed = [this] (auto)
    { schedule_output_check(); };
    wf::signal::connection_t<wf::output_layout_configuration_changed_signal> check_on_layout_changed = [this] (auto)
    { schedule_output_check(); };

    wf::signal::connection_t<wf::reload_config_signal> check_on_config_reload = [this] (auto)
    {
        if (display_transaction.previous) return;
        last_topology.clear();
        schedule_output_check();
    };

    std::unique_ptr<wfde::restore_size_t> restore_size;
    std::unique_ptr<wfde::flyout_panels_t> flyout_panels;

    wfde::event_trace_t event_trace;
    std::string event_trace_path;
    wf::ipc::method_callback trace_events = [this] (const wf::json_t& data)
    {
        if (data.has_member("action") && !data["action"].is_string())
            return wf::ipc::json_error("action must be a string");
        const std::string action = data.has_member("action") ? data["action"].as_string() : "status";
        if (action == "start")
        {
            if (data.has_member("max_events") && !data["max_events"].is_int())
                return wf::ipc::json_error("max_events must be an integer");
            int limit = data.has_member("max_events") ? data["max_events"].as_int() : 100000;
            try
            {
                auto error = event_trace.start(wf::get_core().display, wf::get_core(), limit,
                    [] (wl_client *client)
                    {
                        for (auto view : wf::get_core().get_all_views())
                        {
                            if (view->get_client() != client) continue;
                            auto id = view->get_app_id();
                            if (id.empty()) continue;
                            auto desktop_id = id.size() >= 8 && id.substr(id.size() - 8) == ".desktop" ?
                                id : id + ".desktop";
                            if (auto info = g_desktop_app_info_new(desktop_id.c_str()))
                            {
                                std::string name = g_app_info_get_display_name(G_APP_INFO(info));
                                g_object_unref(info);
                                return name + " [" + id + "]";
                            }
                            return id;
                        }
                        return std::string{};
                    });
                if (!error.empty()) return wf::ipc::json_error(error);
            } catch (const std::exception& error)
            {
                event_trace.stop();
                return wf::ipc::json_error(error.what());
            }
            event_trace_path.clear();
        } else if (action == "stop")
        {
            if (data.has_member("path") && !data["path"].is_string())
                return wf::ipc::json_error("path must be a string");
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            std::string path = data.has_member("path") ? data["path"].as_string() :
                std::string(runtime ? runtime : "/tmp") + "/wfde-trace-" +
                std::to_string(getpid()) + "-" + std::to_string(wf::get_current_time()) + ".json";
            event_trace.stop();
            auto error = event_trace.save(path);
            if (!error.empty()) return wf::ipc::json_error(error);
            event_trace_path = path;
        } else if (action != "status")
        {
            return wf::ipc::json_error("Unknown action");
        }
        auto reply = wf::ipc::json_ok();
        reply["running"] = event_trace.running();
        reply["events"] = uint64_t(event_trace.count());
        reply["cursor_tracing"] = event_trace.has_cursor_tracing();
        reply["dropped_events"] = uint64_t(event_trace.dropped_events());
        reply["path"] = event_trace_path;
        return reply;
    };

    wfde::stall_profiler_t stall_profiler;
    std::string stall_path;
    wf::ipc::method_callback stall_profile = [this] (const wf::json_t& data)
    {
        const std::string action = data.has_member("action") && data["action"].is_string() ?
            data["action"].as_string() : "status";
        if (action == "start")
        {
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            std::string path = data.has_member("path") && data["path"].is_string() ? data["path"].as_string() :
                std::string(runtime ? runtime : "/tmp") + "/wfde-stalls.log";
            int threshold = data.has_member("threshold_ms") && data["threshold_ms"].is_int() ?
                data["threshold_ms"].as_int() : 8;
            int period = data.has_member("period_us") && data["period_us"].is_int() ?
                data["period_us"].as_int() : 1000;
            auto error = stall_profiler.start(path, threshold, period);
            if (!error.empty()) return wf::ipc::json_error(error);
            stall_path = path;
        } else if (action == "stop")
        {
            stall_profiler.stop();
        } else if (action != "status")
        {
            return wf::ipc::json_error("Unknown action");
        }

        auto reply = wf::ipc::json_ok();
        reply["running"] = stall_profiler.running();
        reply["stalls"]  = (int)stall_profiler.stalls();
        reply["path"]    = stall_path;
        return reply;
    };

  public:
    void init() override
    {
        if (const char *path = getenv("WFDE_STALL_PROFILE"); path && *path)
        {
            const char *ms = getenv("WFDE_STALL_MS");
            auto error = stall_profiler.start(path, ms ? atoi(ms) : 8, 1000);
            if (error.empty()) stall_path = path;
            else LOGE("wfde: stall profiler: ", error);
        }

        wf::get_core().connect(&on_parse_extension);
        wfde::warm_up_text("Sans 10"); // taskbar preview titles
        restore_size = std::make_unique<wfde::restore_size_t>();
        flyout_panels = std::make_unique<wfde::flyout_panels_t>();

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
        display_transaction.test_mode = wfde::hardware_accepts_mode;
        repo->register_method("wfde/configure-outputs", configure_outputs);
        repo->register_method("wfde/list-outputs", list_outputs);
        repo->register_method("wfde/pick-view", pick_view);
        wf::get_core().output_layout->connect(&check_on_output_added);
        wf::get_core().output_layout->connect(&check_on_output_removed);
        wf::get_core().output_layout->connect(&check_on_layout_changed);
        wf::get_core().connect(&check_on_config_reload);
        schedule_output_check();
        repo->register_method("wfde/task-preview", task_preview);
        repo->register_method("wfde/stall-profile", stall_profile);
        repo->register_method("wfde/trace-events", trace_events);
        wf::get_core().output_layout->connect(&preview_output_removed);
        wf::get_core().output_layout->connect(&preview_layout_changed);
        wf::get_core().connect(&preview_view_unmapped);
        wf::get_core().connect(&preview_key);
        wf::get_core().connect(&preview_click);
    }

    void fini() override
    {
        restore_size.reset();
        flyout_panels.reset();
        idle_check_outputs.disconnect();
        check_on_output_added.disconnect();
        check_on_output_removed.disconnect();
        check_on_layout_changed.disconnect();
        check_on_config_reload.disconnect();
        close_preview();
        preview_output_removed.disconnect();
        preview_layout_changed.disconnect();
        preview_view_unmapped.disconnect();
        preview_key.disconnect();
        preview_click.disconnect();
        repo->unregister_method("wfde/task-preview");
        repo->unregister_method("wfde/stall-profile");
        repo->unregister_method("wfde/trace-events");
        event_trace.stop();
        stall_profiler.stop();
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
        repo->unregister_method("wfde/list-outputs");
        repo->unregister_method("wfde/pick-view");
        picker.cancel();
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

    wf::ipc::method_callback trigger = [this] (const wf::json_t& data)
    {
        close_preview();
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
