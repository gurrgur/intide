#pragma once
#include <cstdint>

namespace wf
{
    /** Private WFDE tracing bridge. Keep compositor and plugin copies identical. */
    struct render_trace_control_signal
    {
        bool enabled = false;
        int outputs = 0;
    };

    struct render_trace_query_signal
    {
        bool enabled = false;
    };

    struct render_trace_event_signal
    {
        const char* name = "";
        char phase = 'i';
        uintptr_t output = 0;
        const char* output_name = "";
        int64_t timestamp_ns = 0;
        int64_t target_ns = 0;
        int64_t presentation_ns = 0;
        int64_t refresh_ns = 0;
        uint64_t sequence = 0;
        uint64_t vblank_sequence = 0;
        int compositor_ms = -1;
        int client_ms = -1;
        bool presented = false;
        bool vrr = false;
    };
}
