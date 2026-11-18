#include "event-trace.hpp"
#include "presentation-time-client-protocol.h"
#include "presentation-time-server-protocol.h"
#include <cassert>
#include <sys/socket.h>
#include <wayland-client.h>
#include <wayland-server.h>

struct server_state
{
    wl_resource* callback = nullptr;
    wl_resource* feedback = nullptr;
    bool discard = false;
};

struct client_globals
{
    wl_compositor* compositor = nullptr;
    wp_presentation* presentation = nullptr;
};

static void
destroy_surface(wl_client*, wl_resource* surface)
{
    wl_resource_destroy(surface);
}
static void
frame(wl_client* client, wl_resource* surface, uint32_t id)
{
    auto state = static_cast<server_state*>(wl_resource_get_user_data(surface));
    state->callback = wl_resource_create(client, &wl_callback_interface, 1, id);
}
static void
commit(wl_client*, wl_resource* surface)
{
    auto state = static_cast<server_state*>(wl_resource_get_user_data(surface));
    if (state->callback)
    {
        wl_callback_send_done(state->callback, 42);
        wl_resource_destroy(state->callback);
        state->callback = nullptr;
    }
    if (state->feedback)
    {
        if (state->discard)
            wp_presentation_feedback_send_discarded(state->feedback);
        else
        {
            timespec stamp;
            clock_gettime(CLOCK_MONOTONIC, &stamp);
            uint64_t time = uint64_t(stamp.tv_sec) * 1'000'000'000 + stamp.tv_nsec + 410'783;
            uint64_t seconds = time / 1'000'000'000;
            wp_presentation_feedback_send_presented(state->feedback,
                                                    seconds >> 32,
                                                    seconds,
                                                    time % 1'000'000'000,
                                                    8'333'333,
                                                    0,
                                                    99,
                                                    WP_PRESENTATION_FEEDBACK_KIND_VSYNC);
        }
        wl_resource_destroy(state->feedback);
        state->feedback = nullptr;
    }
}
static void
create_surface(wl_client* client, wl_resource* compositor, uint32_t id)
{
    static struct wl_surface_interface implementation{};
    implementation.destroy = destroy_surface;
    implementation.frame = frame;
    implementation.commit = commit;
    auto surface = wl_resource_create(client, &wl_surface_interface, 4, id);
    wl_resource_set_implementation(surface, &implementation, wl_resource_get_user_data(compositor), nullptr);
}
static void
bind_compositor(wl_client* client, void* data, uint32_t, uint32_t id)
{
    static struct wl_compositor_interface implementation{};
    implementation.create_surface = create_surface;
    auto resource = wl_resource_create(client, &wl_compositor_interface, 4, id);
    wl_resource_set_implementation(resource, &implementation, data, nullptr);
}
static void
presentation_feedback(wl_client* client, wl_resource* presentation, wl_resource*, uint32_t id)
{
    auto state = static_cast<server_state*>(wl_resource_get_user_data(presentation));
    state->feedback = wl_resource_create(client, &wp_presentation_feedback_interface, 1, id);
}
static void
bind_presentation(wl_client* client, void* data, uint32_t, uint32_t id)
{
    static struct wp_presentation_interface implementation{};
    implementation.destroy = destroy_surface;
    implementation.feedback = presentation_feedback;
    auto resource = wl_resource_create(client, &wp_presentation_interface, 1, id);
    wl_resource_set_implementation(resource, &implementation, data, nullptr);
    wp_presentation_send_clock_id(resource, CLOCK_MONOTONIC);
}
static void
clock_id(void*, wp_presentation*, uint32_t)
{
}
static const wp_presentation_listener presentation_listener{ clock_id };
static void
feedback_sync(void*, struct wp_presentation_feedback*, wl_output*)
{
}
static void
feedback_presented(void*,
                   struct wp_presentation_feedback* feedback,
                   uint32_t,
                   uint32_t,
                   uint32_t,
                   uint32_t,
                   uint32_t,
                   uint32_t,
                   uint32_t)
{
    wp_presentation_feedback_destroy(feedback);
}
static void
feedback_discarded(void*, struct wp_presentation_feedback* feedback)
{
    wp_presentation_feedback_destroy(feedback);
}
static const wp_presentation_feedback_listener feedback_listener{ feedback_sync,
                                                                  feedback_presented,
                                                                  feedback_discarded };

static void
global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
{
    if (!std::strcmp(interface, "wl_compositor"))
        static_cast<client_globals*>(data)->compositor =
          static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    if (!std::strcmp(interface, "wp_presentation"))
        static_cast<client_globals*>(data)->presentation =
          static_cast<wp_presentation*>(wl_registry_bind(registry, name, &wp_presentation_interface, 1));
}
static void
removed(void*, wl_registry*, uint32_t)
{
}
static void
callback_done(void*, wl_callback* callback, uint32_t)
{
    wl_callback_destroy(callback);
}

int
main(int argc, char** argv)
{
    assert(argc == 2);
    auto display = wl_display_create();
    assert(display);
    auto loop = wl_display_get_event_loop(display);
    wf::signal::provider_t core;
    wfde::event_trace_t trace;
    assert(trace.start(display, core) == "Patched Wayfire render tracing hooks are required");
    assert(!trace.running());
    wf::signal::connection_t<wf::render_trace_control_signal> control = [](auto* event) { ++event->outputs; };
    core.connect(&control);
    assert(trace.start(display, core).empty());
    assert(!trace.has_cursor_tracing()); // Older render hooks remain usable, but capability is explicit.
    trace.stop();
    wf::signal::connection_t<wf::cursor_trace_probe_v1_signal> cursor_probe = [](auto* event)
    { event->supported = true; };
    core.connect(&cursor_probe);
    assert(!trace.start(display, core, 999).empty());
    bool application_ready = false;
    assert(trace
             .start(display,
                    core,
                    100000,
                    [&](wl_client*)
                    { return application_ready ? "Updated application" : "Fixture application"; })
             .empty());
    assert(trace.has_cursor_tracing());
    assert(!trace.start(display, core).empty());
    assert(!trace.save(argv[1]).empty()); // Must stop before file I/O.
    wf::render_trace_query_signal query;
    core.emit(&query);
    assert(query.enabled);

    server_state state;
    assert(wl_global_create(display, &wl_compositor_interface, 4, &state, bind_compositor));
    assert(wl_global_create(display, &wp_presentation_interface, 1, &state, bind_presentation));
    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    auto server_client = wl_client_create(display, sockets[0]);
    assert(server_client);
    auto connection = wl_display_connect_to_fd(sockets[1]);
    assert(connection);
    client_globals globals;
    auto registry = wl_display_get_registry(connection);
    const wl_registry_listener registry_listener{ global, removed };
    wl_registry_add_listener(registry, &registry_listener, &globals);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    wl_display_flush_clients(display);
    assert(wl_display_dispatch(connection) >= 0);
    auto compositor = globals.compositor;
    assert(compositor && globals.presentation);
    wp_presentation_add_listener(globals.presentation, &presentation_listener, nullptr);

    auto surface = wl_compositor_create_surface(compositor);
    auto callback = wl_surface_frame(surface);
    const wl_callback_listener callback_listener{ callback_done };
    wl_callback_add_listener(callback, &callback_listener, nullptr);
    auto feedback = wp_presentation_feedback(globals.presentation, surface);
    wp_presentation_feedback_add_listener(feedback, &feedback_listener, nullptr);
    wl_surface_commit(surface);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    state.discard = true;
    feedback = wp_presentation_feedback(globals.presentation, surface);
    wp_presentation_feedback_add_listener(feedback, &feedback_listener, nullptr);
    wl_surface_commit(surface);
    wl_surface_destroy(surface);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);

    // An actual display.sync callback must not be mistaken for a surface callback.
    auto sync = wl_display_sync(connection);
    wl_callback_add_listener(sync, &callback_listener, nullptr);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);

    // Reuse client object IDs after the delete_id events; give the replacement a new track.
    wl_display_flush_clients(display);
    assert(wl_display_dispatch(connection) >= 0);
    auto replacement = wl_compositor_create_surface(compositor);
    wl_surface_commit(replacement);
    wl_surface_destroy(replacement);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);

    // A second independent client can use the same wire object IDs without sharing tracks.
    int other_sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, other_sockets) == 0);
    auto other_client = wl_client_create(display, other_sockets[0]);
    auto other_connection = wl_display_connect_to_fd(other_sockets[1]);
    assert(other_client && other_connection);
    auto other_registry = wl_display_get_registry(other_connection);
    client_globals other_globals;
    wl_registry_add_listener(other_registry, &registry_listener, &other_globals);
    assert(wl_display_flush(other_connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    wl_display_flush_clients(display);
    assert(wl_display_dispatch(other_connection) >= 0);
    auto other_compositor = other_globals.compositor;
    assert(other_compositor && other_globals.presentation);
    wp_presentation_add_listener(other_globals.presentation, &presentation_listener, nullptr);
    auto other_surface = wl_compositor_create_surface(other_compositor);
    wl_surface_commit(other_surface);
    assert(wl_display_flush(other_connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    wl_client_destroy(other_client);
    wl_surface_destroy(other_surface);
    wp_presentation_destroy(other_globals.presentation);
    wl_compositor_destroy(other_compositor);
    wl_registry_destroy(other_registry);
    wl_display_disconnect(other_connection);

    wf::render_trace_event_signal event;
    event.output = 123;
    event.output_name = "TEST-\"output";
    event.compositor_ms = 1.25;
    event.client_ms = 3.75;
    timespec stamp;
    clock_gettime(CLOCK_MONOTONIC, &stamp);
    event.timestamp_ns = int64_t(stamp.tv_sec) * 1'000'000'000 + stamp.tv_nsec;
    event.name = "callback_deadline";
    event.target_ns = event.timestamp_ns + 5'000'000;
    core.emit(&event);
    event.name = "callbacks_sent";
    event.target_ns = event.timestamp_ns - 1000;
    core.emit(&event);
    event.target_ns = 0;
    event.name = "composition";
    event.phase = 'B';
    core.emit(&event);
    event.phase = 'E';
    core.emit(&event);
    event.name = "presented";
    event.phase = 'i';
    event.sequence = 42;
    event.presented = true;
    event.presentation_ns = event.timestamp_ns + 410'783;
    event.refresh_ns = 8'333'333;
    core.emit(&event);
    // Cursor event addresses are internal cookies; reused addresses still get distinct IDs.
    int cookie;
    wf::cursor_trace_event_v1_signal cursor;
    cursor.source_event = &cookie;
    cursor.timestamp_ns = event.timestamp_ns + 1000;
    auto motion = [&](uint32_t time, bool absolute)
    {
        cursor.output = 0;
        cursor.input_time_msec = time;
        cursor.absolute = absolute;
        cursor.name = "pointer_motion_received";
        core.emit(&cursor);
        cursor.timestamp_ns += 100;
        cursor.name = "cursor_position_updated";
        core.emit(&cursor);
        cursor.timestamp_ns += 100;
        cursor.name = "pointer_dispatch_complete";
        core.emit(&cursor);
        cursor.timestamp_ns += 100;
    };
    motion(UINT32_MAX, false);
    motion(0, true);
    cursor.source_event = nullptr;
    cursor.output = 123;
    cursor.output_name = "TEST-\"output";
    cursor.name = "cursor_state_at_commit";
    cursor.commit_sequence = 0; // Valid wrapped output sequence.
    cursor.hardware_visible = true;
    core.emit(&cursor);
    cursor.commit_sequence = 3;
    core.emit(&cursor); // Same position in another commit is not another latency sample.
    cursor.source_event = &cookie;
    motion(1, false); // Newer movement must not replace the already committed snapshot.
    event.name = "presented";
    event.sequence = 0;
    event.timestamp_ns = cursor.timestamp_ns + 1000;
    event.presentation_ns = event.timestamp_ns + 410'783;
    core.emit(&event);
    event.sequence = 3;
    core.emit(&event);
    cursor.source_event = nullptr;
    cursor.output = 123;
    cursor.name = "software_cursor_draw";
    cursor.hardware_visible = false;
    cursor.software_visible = true;
    core.emit(&cursor);
    cursor.name = "cursor_state_at_commit";
    cursor.commit_sequence = 1;
    core.emit(&cursor);
    event.name = "discarded";
    event.sequence = 1;
    event.presented = false;
    core.emit(&event);
    cursor.commit_sequence = 2;
    core.emit(&cursor);
    event.name = "output_destroyed";
    core.emit(&event);
    event.name = "presented";
    event.sequence = 2;
    event.presented = true;
    core.emit(&event); // Pending state for destroyed output must not match.
    cursor.output = 0;
    cursor.name = "cursor_warp";
    core.emit(&cursor);
    cursor.name = "cursor_image_updated";
    core.emit(&cursor);
    cursor.source_event = &cookie;
    cursor.name = "pointer_motion_received";
    core.emit(&cursor);
    cursor.name = "pointer_dispatch_complete";
    core.emit(&cursor); // Ignored input has no position update and cannot replace the latest position.
    cursor.source_event = nullptr;
    cursor.output = 456;
    cursor.output_name = "HIDDEN";
    cursor.commit_sequence = 10;
    cursor.hardware_visible = cursor.software_visible = false;
    cursor.name = "cursor_state_at_commit";
    core.emit(&cursor);
    event.output = 456;
    event.sequence = 10;
    core.emit(&event); // No age sample for an invisible cursor.
    event.output = 123;
    cursor.output = 0;
    cursor.source_event = &cookie;
    cursor.name = "pointer_motion_received";
    core.emit(&cursor); // Capture stop closes an incomplete dispatch, without a fake position update.
    event.name = "presented";
    application_ready = true;
    trace.stop();
    query.enabled = false;
    core.emit(&query);
    assert(!query.enabled);
    assert(!trace.save(std::string(argv[1]) + ".missing/trace").empty());
    auto link = std::string(argv[1]) + ".link";
    assert(symlink(argv[1], link.c_str()) == 0);
    assert(!trace.save(link).empty());
    assert(trace.save(argv[1]).empty());
    assert(!trace.save(argv[1]).empty()); // Existing file preserved.
    assert(!trace.save("relative.json").empty());
    assert(!trace.save(std::string(argv[1]) + std::string("\0bad", 4)).empty());

    // Stop with live resources; application names must remain bounded, valid UTF-8.
    assert(trace
             .start(display,
                    core,
                    1000,
                    [](wl_client*) { return std::string(99, 'x') + char(0xff) + u8"😀😀😀😀😀😀😀😀😀😀"; })
             .empty());
    surface = wl_compositor_create_surface(compositor);
    callback = wl_surface_frame(surface);
    wl_callback_add_listener(callback, &callback_listener, nullptr);
    wl_surface_commit(surface);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    trace.stop();
    assert(trace.save(std::string(argv[1]) + ".interrupted").empty());

    // Bounded recording, rediscovery of existing resources, and client disconnect.
    assert(trace.start(display, core, 1000).empty());
    wl_surface_commit(surface);
    assert(wl_display_flush(connection) >= 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    for (int i = 0; i < 2000; ++i)
        core.emit(&event);
    assert(trace.count() == 1000);
    assert(trace.dropped_events() > 0);
    wl_client_destroy(server_client);
    trace.stop();
    assert(trace.save(std::string(argv[1]) + ".bounded").empty());
    wl_surface_destroy(surface);
    wp_presentation_destroy(globals.presentation);
    wl_compositor_destroy(compositor);
    wl_registry_destroy(registry);
    wl_display_disconnect(connection);
    wl_display_destroy(display);
}
