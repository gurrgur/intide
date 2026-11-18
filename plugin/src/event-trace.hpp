#pragma once

#include "../common/render-trace.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <glib.h>
#include <map>
#include <memory>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <wayfire/nonstd/json.hpp>
#include <wayfire/signal-provider.hpp>
#include <wayland-server-core.h>

namespace wfde
{
    /** Main-thread recorder. No trace writes or JSON serialization on capture paths. */
    class event_trace_t
    {
        struct track_t
        {
            int id, process;
            std::string name, process_name;
        };
        struct event_t
        {
            int64_t time = 0, target = 0, presentation = 0, refresh = 0;
            uint64_t sequence = 0, object = 0, vblank = 0;
            int track = 0;
            double compositor = -1, client = -1;
            char phase = 'i';
            bool presented = false, vrr = false, feedback = false;
            bool cursor = false, cursor_snapshot = false, cursor_feedback = false;
            bool first_cursor_feedback = false;
            bool hardware = false, software = false, absolute = false, input_timestamp = false;
            uint64_t motion_id = 0;
            uint32_t input_msec = 0;
            int64_t position_time = 0;
            uint32_t output_resource = 0, presentation_flags = 0;
            std::array<char, 40> name{};
        };
        struct client_t
        {
            wl_listener destroy;
            event_trace_t* owner;
            wl_client* client;
            int serial;
            pid_t pid;
            std::array<char, 128> application{};
        };
        struct surface_t
        {
            wl_listener destroy;
            event_trace_t* owner;
            wl_resource* resource;
            int track, client;
            uint64_t commits = 0;
            uint32_t buffer = 0;
            bool waiting = false;
        };

        struct feedback_t
        {
            int track;
            uint64_t commit;
            uint32_t output = 0;
        };

        bool active = false, exhausted = false, cursor_supported = false;
        int pointer_track = 0;
        uint64_t next_motion = 1;
        event_t latest_position;
        std::map<const void*, event_t> motions;
        std::map<uintptr_t, int> cursor_outputs;
        std::map<uintptr_t, uint64_t> cursor_feedback_motion;
        std::map<std::pair<uintptr_t, uint32_t>, event_t> cursor_commits;
        size_t limit = 0, dropped = 0;
        int64_t origin = 0, stopped = 0;
        int next_client = 1;
        wl_protocol_logger* logger = nullptr;
        wf::signal::provider_t* core = nullptr;
        std::function<std::string(wl_client*)> resolve_application;
        std::vector<track_t> tracks;
        std::vector<event_t> events;
        std::map<wl_client*, std::unique_ptr<client_t>> clients;
        std::map<wl_resource*, std::unique_ptr<surface_t>> surfaces;
        std::map<int, surface_t*> surface_tracks;
        std::map<std::pair<int, uint32_t>, int> callbacks;
        std::map<std::pair<int, uint32_t>, feedback_t> presentations;
        std::map<uintptr_t, int> outputs;

        static int64_t now()
        {
            timespec value;
            clock_gettime(CLOCK_MONOTONIC, &value);
            return int64_t(value.tv_sec) * 1'000'000'000 + value.tv_nsec;
        }

        bool full() const { return exhausted || events.size() >= limit || tracks.size() >= limit; }

        int track(int process, std::string name, std::string process_name)
        {
            int id = tracks.size() + 1;
            tracks.push_back({ id, process, std::move(name), std::move(process_name) });
            return id;
        }

        void record(event_t event, const char* name)
        {
            if (!active)
                return;
            if (full())
            {
                ++dropped;
                return;
            }
            std::snprintf(event.name.data(), event.name.size(), "%s", name);
            if (!event.time)
                event.time = now();
            events.push_back(event);
        }

        void surface_event(surface_t& surface, const char* name, char phase = 'i', uint64_t object = 0)
        {
            event_t event;
            event.track = surface.track;
            event.sequence = surface.commits;
            event.object = object;
            event.phase = phase;
            record(event, name);
        }

        static void client_destroyed(wl_listener* listener, void*)
        {
            auto entry = reinterpret_cast<client_t*>(listener);
            auto self = entry->owner;
            int serial = entry->serial;
            for (auto it = self->callbacks.begin(); it != self->callbacks.end();)
            {
                if (it->first.first == serial)
                    it = self->callbacks.erase(it);
                else
                    ++it;
            }
            for (auto it = self->presentations.begin(); it != self->presentations.end();)
            {
                if (it->first.first == serial)
                    it = self->presentations.erase(it);
                else
                    ++it;
            }
            wl_list_remove(&entry->destroy.link);
            self->clients.erase(entry->client);
        }

        static void surface_destroyed(wl_listener* listener, void*)
        {
            auto entry = reinterpret_cast<surface_t*>(listener);
            auto self = entry->owner;
            if (entry->waiting)
            {
                self->surface_event(*entry, "response_interrupted");
                self->surface_event(*entry, "callback_to_next_commit", 'E');
            }
            self->surface_event(*entry, "surface_destroyed");
            for (auto it = self->callbacks.begin(); it != self->callbacks.end();)
            {
                if (it->second == entry->track)
                    it = self->callbacks.erase(it);
                else
                    ++it;
            }
            wl_list_remove(&entry->destroy.link);
            self->surface_tracks.erase(entry->track);
            self->surfaces.erase(entry->resource);
        }

        void name_client(client_t& entry)
        {
            std::string name = resolve_application ? resolve_application(entry.client) : "";
            if (name.empty())
            {
                if (entry.application[0])
                    return;
                auto path = "/proc/" + std::to_string(entry.pid) + "/comm";
                if (FILE* file = std::fopen(path.c_str(), "r"))
                {
                    char buffer[128]{};
                    bool read = std::fgets(buffer, sizeof(buffer), file);
                    std::fclose(file);
                    if (read)
                        name = buffer;
                    if (!name.empty() && name.back() == '\n')
                        name.pop_back();
                }
            }
            if (!name.empty())
            {
                std::unique_ptr<char, decltype(&g_free)> utf8(g_utf8_make_valid(name.data(), name.size()),
                                                              g_free);
                size_t bytes = std::min(std::strlen(utf8.get()), entry.application.size() - 1);
                while (bytes && (static_cast<unsigned char>(utf8.get()[bytes]) & 0xc0) == 0x80)
                    --bytes;
                std::memcpy(entry.application.data(), utf8.get(), bytes);
                entry.application[bytes] = '\0';
            }
        }

        static std::string client_label(const client_t& entry)
        {
            std::string prefix = entry.application[0] ? std::string(entry.application.data()) + " — " : "";
            return prefix + "Client #" + std::to_string(entry.serial) + " (PID " + std::to_string(entry.pid) +
                   ")";
        }

        client_t& client(wl_client* client)
        {
            auto it = clients.find(client);
            if (it != clients.end())
                return *it->second;
            auto entry = std::make_unique<client_t>();
            entry->owner = this;
            entry->client = client;
            entry->serial = next_client++;
            uid_t uid;
            gid_t gid;
            wl_client_get_credentials(client, &entry->pid, &uid, &gid);
            name_client(*entry);
            entry->destroy.notify = client_destroyed;
            auto& result = *entry;
            clients.emplace(client, std::move(entry));
            wl_client_add_destroy_listener(client, &result.destroy);
            return result;
        }

        surface_t& surface(wl_resource* resource)
        {
            auto it = surfaces.find(resource);
            if (it != surfaces.end())
                return *it->second;
            auto& owner = client(wl_resource_get_client(resource));
            auto entry = std::make_unique<surface_t>();
            entry->owner = this;
            entry->resource = resource;
            entry->client = owner.serial;
            entry->track = track(owner.serial + 1,
                                 "wl_surface@" + std::to_string(wl_resource_get_id(resource)) + " (#" +
                                   std::to_string(tracks.size() + 1) + ")",
                                 client_label(owner));
            entry->destroy.notify = surface_destroyed;
            auto& result = *entry;
            surfaces.emplace(resource, std::move(entry));
            wl_resource_add_destroy_listener(resource, &result.destroy);
            surface_tracks[result.track] = &result;
            surface_event(result, "surface_observed");
            return result;
        }

        static void protocol(void* data,
                             wl_protocol_logger_type direction,
                             const wl_protocol_logger_message* message)
        {
            auto self = static_cast<event_trace_t*>(data);
            try
            {
                protocol_impl(data, direction, message);
            }
            catch (...)
            {
                self->exhausted = true;
                ++self->dropped;
            }
        }

        static void protocol_impl(void* data,
                                  wl_protocol_logger_type direction,
                                  const wl_protocol_logger_message* message)
        {
            auto self = static_cast<event_trace_t*>(data);
            const char* interface = wl_resource_get_class(message->resource);
            const char* name = message->message->name;
            bool request = direction == WL_PROTOCOL_LOGGER_REQUEST;
            bool selected_surface =
              request && !std::strcmp(interface, "wl_surface") &&
              (!std::strcmp(name, "frame") || !std::strcmp(name, "attach") || !std::strcmp(name, "commit"));
            bool callback_done =
              !request && !std::strcmp(interface, "wl_callback") && !std::strcmp(name, "done");
            bool delete_id =
              !request && !std::strcmp(interface, "wl_display") && !std::strcmp(name, "delete_id");
            bool presentation_request =
              request && !std::strcmp(interface, "wp_presentation") && !std::strcmp(name, "feedback");
            bool presentation_event = !request && !std::strcmp(interface, "wp_presentation_feedback") &&
                                      (!std::strcmp(name, "presented") || !std::strcmp(name, "discarded") ||
                                       !std::strcmp(name, "sync_output"));
            if (!self->active || (!selected_surface && !callback_done && !delete_id &&
                                  !presentation_request && !presentation_event))
                return;
            if (delete_id)
            {
                auto client = self->clients.find(wl_resource_get_client(message->resource));
                if (client != self->clients.end())
                {
                    auto key = std::make_pair(client->second->serial, message->arguments[0].u);
                    self->callbacks.erase(key);
                    self->presentations.erase(key);
                }
                return;
            }
            if (self->full())
            {
                ++self->dropped;
                return;
            }

            if (presentation_request)
            {
                auto resource = reinterpret_cast<wl_resource*>(message->arguments[0].o);
                if (!resource)
                    return;
                auto& surface = self->surface(resource);
                if (self->presentations.size() >= self->limit)
                {
                    ++self->dropped;
                    return;
                }
                auto id = message->arguments[1].n;
                self->presentations[{ surface.client, id }] = { surface.track, surface.commits + 1 };
                self->surface_event(surface, "presentation_requested", 'i', id);
                return;
            }
            if (presentation_event)
            {
                auto client = self->clients.find(wl_resource_get_client(message->resource));
                if (client == self->clients.end())
                    return;
                auto key = std::make_pair(client->second->serial, wl_resource_get_id(message->resource));
                auto found = self->presentations.find(key);
                if (found == self->presentations.end())
                    return;
                event_t event;
                event.track = found->second.track;
                event.sequence = found->second.commit;
                event.object = key.second;
                event.feedback = true;
                if (!std::strcmp(name, "sync_output"))
                {
                    found->second.output =
                      wl_resource_get_id(reinterpret_cast<wl_resource*>(message->arguments[0].o));
                    event.output_resource = found->second.output;
                    self->record(event, "presentation_sync_output");
                    return;
                }
                event.output_resource = found->second.output;
                self->presentations.erase(found);
                if (!std::strcmp(name, "presented"))
                {
                    const auto args = message->arguments;
                    uint64_t seconds = (uint64_t(args[0].u) << 32) | args[1].u;
                    if (seconds <= uint64_t(INT64_MAX - args[2].u) / 1'000'000'000 &&
                        args[2].u < 1'000'000'000)
                        event.presentation = int64_t(seconds * 1'000'000'000 + args[2].u);
                    event.refresh = args[3].u;
                    event.vblank = (uint64_t(args[4].u) << 32) | args[5].u;
                    event.presentation_flags = args[6].u;
                    event.presented = true;
                }
                self->record(event, event.presented ? "client_presented" : "client_discarded");
                return;
            }
            if (selected_surface)
            {
                auto& surface = self->surface(message->resource);
                if (!std::strcmp(name, "frame"))
                {
                    auto id = message->arguments[0].n;
                    if (self->callbacks.size() >= self->limit)
                    {
                        ++self->dropped;
                        return;
                    }
                    self->callbacks[{ surface.client, id }] = surface.track;
                    self->surface_event(surface, "frame_requested", 'i', id);
                }
                else if (!std::strcmp(name, "attach"))
                {
                    auto buffer = reinterpret_cast<wl_resource*>(message->arguments[0].o);
                    surface.buffer = buffer ? wl_resource_get_id(buffer) : 0;
                    self->surface_event(surface, "buffer_attached", 'i', surface.buffer);
                }
                else
                {
                    ++surface.commits;
                    self->surface_event(surface, "commit_received", 'i', surface.buffer);
                    if (surface.waiting)
                    {
                        self->surface_event(surface, "callback_to_next_commit", 'E');
                        surface.waiting = false;
                    }
                }
            }
            else
            {
                auto client = self->clients.find(wl_resource_get_client(message->resource));
                if (client == self->clients.end())
                    return;
                auto key = std::make_pair(client->second->serial, wl_resource_get_id(message->resource));
                auto callback = self->callbacks.find(key);
                if (callback == self->callbacks.end())
                    return; // Not a surface frame callback (e.g. display.sync).
                int track = callback->second;
                self->callbacks.erase(callback);
                auto found = self->surface_tracks.find(track);
                if (found == self->surface_tracks.end())
                    return;
                auto& surface = *found->second;
                self->surface_event(surface, "frame_callback_sent", 'i', key.second);
                if (!surface.waiting)
                {
                    self->surface_event(surface, "callback_to_next_commit", 'B', key.second);
                    surface.waiting = true;
                }
            }
        }

        void record_cursor(wf::cursor_trace_event_v1_signal* source)
        {
            if (!active)
                return;
            if (full())
            {
                ++dropped;
                return;
            }
            event_t event;
            event.cursor = true;
            event.time = source->timestamp_ns ? source->timestamp_ns : now();
            event.absolute = source->absolute;
            event.input_timestamp = source->source_event != nullptr;
            event.input_msec = source->input_time_msec;
            const bool begin = !std::strcmp(source->name, "pointer_motion_received");
            const bool end = !std::strcmp(source->name, "pointer_dispatch_complete");
            const bool position = !std::strcmp(source->name, "cursor_position_updated") ||
                                  !std::strcmp(source->name, "cursor_warp");
            if (source->output)
            {
                auto found = cursor_outputs.find(source->output);
                if (found == cursor_outputs.end())
                {
                    int id = track(1, std::string("Output ") + source->output_name + " / cursor", "Wayfire");
                    found = cursor_outputs.emplace(source->output, id).first;
                }
                event = latest_position;
                event.cursor = true;
                event.cursor_snapshot = true;
                event.track = found->second;
                event.time = source->timestamp_ns ? source->timestamp_ns : now();
                event.hardware = source->hardware_visible;
                event.software = source->software_visible;
                const bool commit = !std::strcmp(source->name, "cursor_state_at_commit");
                event.sequence = commit ? source->commit_sequence : 0;
                record(event, source->name);
                if (commit)
                {
                    if (cursor_commits.size() < limit)
                        cursor_commits[{ source->output, source->commit_sequence }] = event;
                    else
                        ++dropped;
                }
                return;
            }
            if (!pointer_track)
                pointer_track = track(1, "Pointer input & position", "Wayfire");
            event.track = pointer_track;
            auto pending = motions.find(source->source_event);
            if (begin)
            {
                if (pending != motions.end())
                {
                    auto interrupted = pending->second;
                    interrupted.time = event.time;
                    record(interrupted, "pointer_dispatch_interrupted");
                    interrupted.phase = 'E';
                    record(interrupted, "pointer_motion_dispatch");
                    motions.erase(pending);
                }
                event.motion_id = next_motion++;
                record(event, source->name);
                if (motions.size() < limit && source->source_event)
                    motions[source->source_event] = event;
                event.phase = 'B';
                record(event, "pointer_motion_dispatch");
                return;
            }
            if (pending != motions.end())
            {
                event.motion_id = pending->second.motion_id;
                event.input_msec = pending->second.input_msec;
                event.absolute = pending->second.absolute;
            }
            if (position)
            {
                if (!event.motion_id)
                    event.motion_id = next_motion++;
                event.position_time = event.time;
                latest_position = event;
            }
            record(event, source->name);
            if (end && pending != motions.end())
            {
                event.phase = 'E';
                record(event, "pointer_motion_dispatch");
                motions.erase(pending);
            }
        }

        wf::signal::connection_t<wf::cursor_trace_event_v1_signal> cursor_events =
          [this](wf::cursor_trace_event_v1_signal* event)
        {
            try
            {
                record_cursor(event);
            }
            catch (...)
            {
                exhausted = true;
                ++dropped;
            }
        };

        void cursor_presentation(wf::render_trace_event_signal* source)
        {
            auto found = cursor_commits.find({ source->output, uint32_t(source->sequence) });
            if (found == cursor_commits.end())
                return;
            auto event = found->second;
            cursor_commits.erase(found);
            event.time = source->timestamp_ns;
            event.presentation = source->presentation_ns;
            event.refresh = source->refresh_ns;
            event.vblank = source->vblank_sequence;
            event.presented = source->presented;
            event.cursor_feedback = true;
            if (source->presented && event.motion_id > 0)
            {
                auto& previous = cursor_feedback_motion[source->output];
                event.first_cursor_feedback = event.motion_id > previous;
                previous = std::max(previous, event.motion_id);
            }
            record(event, source->presented ? "cursor_presentation_feedback" : "cursor_commit_discarded");
        }

        wf::signal::connection_t<wf::render_trace_query_signal> query =
          [this](wf::render_trace_query_signal* event) { event->enabled = active; };
        wf::signal::connection_t<wf::render_trace_event_signal> native =
          [this](wf::render_trace_event_signal* event)
        {
            try
            {
                native_event(event);
            }
            catch (...)
            {
                exhausted = true;
                ++dropped;
            }
        };

        void native_event(wf::render_trace_event_signal* event)
        {
            if (!active)
                return;
            if (full())
            {
                ++dropped;
                return;
            }
            auto it = outputs.find(event->output);
            if (it == outputs.end())
            {
                int id = track(1, std::string("Output ") + event->output_name, "Wayfire");
                it = outputs.emplace(event->output, id).first;
            }
            event_t entry;
            entry.track = it->second;
            entry.time = event->timestamp_ns;
            entry.target = event->target_ns;
            entry.presentation = event->presentation_ns;
            entry.refresh = event->refresh_ns;
            entry.sequence = event->sequence;
            entry.vblank = event->vblank_sequence;
            entry.phase = event->phase;
            entry.compositor = std::isfinite(event->compositor_ms) ? event->compositor_ms : -1;
            entry.client = std::isfinite(event->client_ms) ? event->client_ms : -1;
            entry.presented = event->presented;
            entry.vrr = event->vrr;
            record(entry, event->name);
            if (!std::strcmp(event->name, "presented") || !std::strcmp(event->name, "discarded"))
                cursor_presentation(event);
            if (!std::strcmp(event->name, "output_destroyed"))
            {
                cursor_outputs.erase(event->output);
                cursor_feedback_motion.erase(event->output);
                for (auto pending = cursor_commits.begin(); pending != cursor_commits.end();)
                {
                    if (pending->first.first == event->output)
                        pending = cursor_commits.erase(pending);
                    else
                        ++pending;
                }
                outputs.erase(it);
            }
        }

      public:
        ~event_trace_t() { stop(); }
        bool running() const { return active; }
        bool has_cursor_tracing() const { return cursor_supported; }
        size_t count() const { return events.size(); }
        size_t dropped_events() const { return dropped; }

        std::string start(wl_display* display,
                          wf::signal::provider_t& provider,
                          int max_events = 100000,
                          std::function<std::string(wl_client*)> application_name = {})
        {
            if (active)
                return "Trace already running";
            if (max_events < 1000 || max_events > 1000000)
                return "max_events must be 1000..1000000";
            events.clear();
            tracks.clear();
            outputs.clear();
            callbacks.clear();
            presentations.clear();
            limit = max_events;
            dropped = 0;
            exhausted = false;
            next_client = 1;
            cursor_supported = false;
            pointer_track = 0;
            next_motion = 1;
            latest_position = {};
            motions.clear();
            cursor_outputs.clear();
            cursor_feedback_motion.clear();
            cursor_commits.clear();
            origin = now();
            stopped = 0;
            events.reserve(limit);
            core = &provider;
            resolve_application = std::move(application_name);
            active = true;
            provider.connect(&query);
            provider.connect(&native);
            provider.connect(&cursor_events);
            wf::cursor_trace_probe_v1_signal cursor_probe;
            provider.emit(&cursor_probe);
            cursor_supported = cursor_probe.supported;
            logger = wl_display_add_protocol_logger(display, protocol, this);
            if (!logger)
            {
                stop();
                return "Could not create Wayland protocol logger";
            }
            wf::render_trace_control_signal control;
            control.enabled = true;
            provider.emit(&control);
            if (!control.outputs)
            {
                stop();
                return "Patched Wayfire render tracing hooks are required";
            }
            return "";
        }

        void stop()
        {
            if (!active)
                return;
            if (logger)
                wl_protocol_logger_destroy(logger);
            logger = nullptr;
            for (auto& [resource, surface] : surfaces)
            {
                if (surface->waiting)
                {
                    surface_event(*surface, "response_interrupted");
                    surface_event(*surface, "callback_to_next_commit", 'E');
                }
                wl_list_remove(&surface->destroy.link);
            }
            for (auto& [client, entry] : clients)
            {
                try
                {
                    name_client(*entry);
                    const auto label = client_label(*entry);
                    for (auto& track : tracks)
                        if (track.process == entry->serial + 1)
                            track.process_name = label;
                }
                catch (...)
                {
                } // Names are best-effort; always detach lifetime listeners.
                wl_list_remove(&entry->destroy.link);
            }
            surfaces.clear();
            surface_tracks.clear();
            clients.clear();
            callbacks.clear();
            presentations.clear();
            for (auto& [cookie, event] : motions)
            {
                auto interrupted = event;
                interrupted.time = now();
                record(interrupted, "pointer_dispatch_interrupted");
                interrupted.phase = 'E';
                record(interrupted, "pointer_motion_dispatch");
            }
            motions.clear();
            cursor_commits.clear();
            stopped = now();
            active = false;
            wf::render_trace_control_signal control;
            core->emit(&control);
            native.disconnect();
            cursor_events.disconnect();
            query.disconnect();
            core = nullptr;
            resolve_application = {};
        }

        /** Export only after capture stops; exclusive creation prevents overwrites/symlink attacks. */
        std::string save(const std::string& path)
        {
            if (active)
                return "Stop recording before exporting";
            if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos)
                return "Trace path must be an absolute filename";
            int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0)
                return std::string("Cannot create trace: ") + std::strerror(errno);
            FILE* file = fdopen(fd, "w");
            if (!file)
            {
                close(fd);
                unlink(path.c_str());
                return "Cannot open trace stream";
            }
            try
            {
                bool first = true;
                std::fputs("{\"traceEvents\":[", file);
                auto write = [&](const wf::json_t& event)
                {
                    if (!first)
                        std::fputc(',', file);
                    first = false;
                    auto json = event.serialize();
                    std::fwrite(json.data(), 1, json.size(), file);
                };
                for (auto& track : tracks)
                {
                    wf::json_t process;
                    process["ph"] = "M";
                    process["name"] = "process_name";
                    process["pid"] = track.process;
                    process["args"]["name"] = track.process_name;
                    write(process);
                    wf::json_t thread;
                    thread["ph"] = "M";
                    thread["name"] = "thread_name";
                    thread["pid"] = track.process;
                    thread["tid"] = track.id;
                    thread["args"]["name"] = track.name;
                    write(thread);
                }
                wf::json_t summary;
                summary["name"] = dropped ? "capture_stopped (truncated)" : "capture_stopped";
                summary["cat"] = "diagnostics";
                summary["ph"] = "i";
                summary["s"] = "g";
                summary["pid"] = 1;
                summary["tid"] = 0;
                summary["ts"] = double(stopped - origin) / 1000.0;
                summary["args"]["dropped_events"] = uint64_t(dropped);
                write(summary);
                for (auto& event : events)
                {
                    auto& track = tracks.at(event.track - 1);
                    wf::json_t json;
                    json["name"] = event.name.data();
                    json["cat"] = event.cursor ? "cursor" : track.process == 1 ? "wayfire" : "wayland";
                    json["ph"] = std::string(1, event.phase);
                    json["pid"] = track.process;
                    json["tid"] = event.track;
                    json["ts"] = double(event.time - origin) / 1000.0;
                    if (event.phase == 'i')
                        json["s"] = "t";
                    json["args"]["sequence"] = event.sequence;
                    json["args"]["object_id"] = event.object;
                    if (track.process == 1 && !event.cursor)
                    {
                        json["args"]["target_ns"] = event.target;
                        if (event.target && (std::strstr(event.name.data(), "timer_fired") ||
                                             !std::strcmp(event.name.data(), "callbacks_sent") ||
                                             !std::strcmp(event.name.data(), "repaint_immediate")))
                            json["args"]["lateness_ns"] = event.time - event.target;
                        json["args"]["compositor_budget_ms"] = event.compositor;
                        json["args"]["client_budget_ms"] = event.client;
                        json["args"]["presented"] = event.presented;
                        json["args"]["vrr"] = event.vrr;
                    }
                    if (track.process == 1 || event.feedback)
                    {
                        json["args"]["presentation_ns"] = event.presentation;
                        json["args"]["refresh_ns"] = event.refresh;
                        json["args"]["vblank_sequence"] = event.vblank;
                        json["args"]["presented"] = event.presented;
                    }
                    if (event.feedback)
                    {
                        json["args"]["output_resource_id"] = event.output_resource;
                        json["args"]["presentation_flags"] = event.presentation_flags;
                    }
                    if (event.cursor)
                    {
                        json["args"][event.cursor_snapshot ? "latest_position_sequence" : "motion_id"] =
                          event.motion_id;
                        if (event.input_timestamp)
                        {
                            json["args"]["input_time_msec"] = event.input_msec;
                            json["args"]["absolute"] = event.absolute;
                        }
                        if (event.cursor_snapshot)
                        {
                            json["args"]["hardware_cursor_visible"] = event.hardware;
                            json["args"]["software_cursor_visible"] = event.software;
                            json["args"]["position_update_ns"] = event.position_time;
                        }
                        if (!std::strcmp(event.name.data(), "cursor_state_at_commit") ||
                            event.cursor_feedback)
                            json["args"]["output_commit_sequence"] = event.sequence;
                        if (event.cursor_feedback)
                            json["args"]["first_feedback_for_position"] = event.first_cursor_feedback;
                        if (event.cursor_feedback && event.presented && event.first_cursor_feedback &&
                            (event.hardware || event.software) && event.position_time > 0 &&
                            event.presentation >= event.position_time &&
                            event.presentation <= event.time + std::max<int64_t>(0, event.refresh / 2))
                            json["args"]["latest_position_age_ns"] = event.presentation - event.position_time;
                    }
                    write(json);
                    if (event.presented && event.presentation >= origin &&
                        event.presentation <= event.time + std::max<int64_t>(0, event.refresh / 2))
                    {
                        json["name"] = event.cursor_feedback ? "cursor commit presentation (reported)"
                                       : event.feedback      ? "client presentation (reported)"
                                                             : "presentation (reported)";
                        json["ts"] = double(event.presentation - origin) / 1000.0;
                        write(json);
                    }
                    if (event.target && (!std::strcmp(event.name.data(), "callback_deadline") ||
                                         !std::strcmp(event.name.data(), "composition_deadline") ||
                                         !std::strcmp(event.name.data(), "presentation_deadline")))
                    {
                        json["name"] = std::string(event.name.data()) + " (target)";
                        json["ph"] = "i";
                        json["s"] = "t";
                        json["ts"] = double(event.target - origin) / 1000.0;
                        write(json);
                    }
                }
                std::fprintf(file,
                             "],\"displayTimeUnit\":\"ms\",\"metadata\":{\"clock\":\"CLOCK_MONOTONIC\","
                             "\"origin_ns\":%lld,\"wayfire_pid\":%d,\"dropped_events\":%zu,\"max_events\":%"
                             "zu,\"cursor_tracing\":%s}}\n",
                             (long long)origin,
                             getpid(),
                             dropped,
                             limit,
                             cursor_supported ? "true" : "false");
                bool failed = std::ferror(file);
                if (std::fclose(file))
                    failed = true;
                file = nullptr;
                if (failed)
                {
                    unlink(path.c_str());
                    return "Could not finish trace file; capture retained for retry";
                }
                return "";
            }
            catch (...)
            {
                if (file)
                    std::fclose(file);
                unlink(path.c_str());
                return "Could not serialize trace; capture retained for retry";
            }
        }
    };
}
