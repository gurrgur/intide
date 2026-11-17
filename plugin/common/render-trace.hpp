#pragma once
#include <cstdint>

namespace wf
{
    /** Private WFDE tracing bridge. Keep compositor and plugin copies identical. */
    struct render_trace_control_v2_signal
    {
        bool enabled = false;
        int outputs = 0;
    };

    struct render_trace_query_v2_signal
    {
        bool enabled = false;
    };

    struct render_trace_event_v2_signal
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
        double compositor_ms = -1;
        double client_ms = -1;
        bool presented = false;
        bool vrr = false;
    };

    // Versioned identities reject mixed int/double tracing binaries without reading incompatible data.
    using render_trace_control_signal = render_trace_control_v2_signal;
    using render_trace_query_signal = render_trace_query_v2_signal;
    using render_trace_event_signal = render_trace_event_v2_signal;
}
