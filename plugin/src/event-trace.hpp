#pragma once

#include "../common/render-trace.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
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
    /** Main-thread recorder. No files or JSON serialization on capture paths. */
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
            int track = 0, compositor = -1, client = -1;
            char phase = 'i';
            bool presented = false, vrr = false;
            std::array<char, 40> name{};
        };
        struct client_t
        {
            wl_listener destroy;
            event_trace_t* owner;
            wl_client* client;
            int serial;
            pid_t pid;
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

        bool active = false, exhausted = false;
        size_t limit = 0, dropped = 0;
        int64_t origin = 0, stopped = 0;
        int next_client = 1;
        wl_protocol_logger* logger = nullptr;
        wf::signal::provider_t* core = nullptr;
        std::vector<track_t> tracks;
        std::vector<event_t> events;
        std::map<wl_client*, std::unique_ptr<client_t>> clients;
        std::map<wl_resource*, std::unique_ptr<surface_t>> surfaces;
        std::map<int, surface_t*> surface_tracks;
        std::map<std::pair<int, uint32_t>, int> callbacks;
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
            entry->track =
              track(owner.serial + 1,
                    "wl_surface@" + std::to_string(wl_resource_get_id(resource)) + " (#" +
                      std::to_string(tracks.size() + 1) + ")",
                    "Client #" + std::to_string(owner.serial) + " (PID " + std::to_string(owner.pid) + ")");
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
            if (!self->active || (!selected_surface && !callback_done && !delete_id))
                return;
            if (delete_id)
            {
                auto client = self->clients.find(wl_resource_get_client(message->resource));
                if (client != self->clients.end())
                    self->callbacks.erase({ client->second->serial, message->arguments[0].u });
                return;
            }
            if (self->full())
            {
                ++self->dropped;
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
            entry.compositor = event->compositor_ms;
            entry.client = event->client_ms;
            entry.presented = event->presented;
            entry.vrr = event->vrr;
            record(entry, event->name);
            if (!std::strcmp(event->name, "output_destroyed"))
                outputs.erase(it);
        }

      public:
        ~event_trace_t() { stop(); }
        bool running() const { return active; }
        size_t count() const { return events.size(); }
        size_t dropped_events() const { return dropped; }

        std::string start(wl_display* display, wf::signal::provider_t& provider, int max_events = 100000)
        {
            if (active)
                return "Trace already running";
            if (max_events < 1000 || max_events > 1000000)
                return "max_events must be 1000..1000000";
            events.clear();
            tracks.clear();
            outputs.clear();
            callbacks.clear();
            limit = max_events;
            dropped = 0;
            exhausted = false;
            next_client = 1;
            origin = now();
            stopped = 0;
            events.reserve(limit);
            core = &provider;
            active = true;
            provider.connect(&query);
            provider.connect(&native);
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
                wl_list_remove(&entry->destroy.link);
            surfaces.clear();
            surface_tracks.clear();
            clients.clear();
            callbacks.clear();
            stopped = now();
            active = false;
            wf::render_trace_control_signal control;
            core->emit(&control);
            native.disconnect();
            query.disconnect();
            core = nullptr;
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
                    json["cat"] = track.process == 1 ? "wayfire" : "wayland";
                    json["ph"] = std::string(1, event.phase);
                    json["pid"] = track.process;
                    json["tid"] = event.track;
                    json["ts"] = double(event.time - origin) / 1000.0;
                    if (event.phase == 'i')
                        json["s"] = "t";
                    json["args"]["sequence"] = event.sequence;
                    json["args"]["object_id"] = event.object;
                    if (track.process == 1)
                    {
                        json["args"]["target_ns"] = event.target;
                        if (event.target && (std::strstr(event.name.data(), "timer_fired") ||
                            !std::strcmp(event.name.data(), "callbacks_sent") ||
                            !std::strcmp(event.name.data(), "repaint_immediate")))
                            json["args"]["lateness_ns"] = event.time - event.target;
                        json["args"]["presentation_ns"] = event.presentation;
                        json["args"]["refresh_ns"] = event.refresh;
                        json["args"]["vblank_sequence"] = event.vblank;
                        json["args"]["compositor_budget_ms"] = event.compositor;
                        json["args"]["client_budget_ms"] = event.client;
                        json["args"]["presented"] = event.presented;
                        json["args"]["vrr"] = event.vrr;
                    }
                    write(json);
                    if (event.presented && event.presentation >= origin && event.presentation <= event.time)
                    {
                        json["name"] = "presentation (reported)";
                        json["ts"] = double(event.presentation - origin) / 1000.0;
                        write(json);
                    }
                    if (event.target && (!std::strcmp(event.name.data(), "callback_deadline") ||
                        !std::strcmp(event.name.data(), "composition_deadline")))
                    {
                        json["name"] = std::string(event.name.data()) + " (target)";
                        json["ph"] = "i";
                        json["s"] = "t";
                        json["ts"] = double(event.target - origin) / 1000.0;
                        write(json);
                    }
                }
                std::fprintf(
                  file,
                  "],\"displayTimeUnit\":\"ms\",\"metadata\":{\"clock\":\"CLOCK_MONOTONIC\","
                  "\"origin_ns\":%lld,\"wayfire_pid\":%d,\"dropped_events\":%zu,\"max_events\":%zu}}\n",
                  (long long)origin,
                  getpid(),
                  dropped,
                  limit);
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
