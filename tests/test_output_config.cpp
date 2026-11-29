// Synthetic outputs only: never connects to a compositor or DRM device.
#include "../plugin/src/output-config.hpp"
#include <cassert>
#include <iostream>
#include <vector>

using namespace wfde;

int main()
{
    wlr_output output{}, other{};
    output.name = const_cast<char*>("eDP-1");
    other.name = const_cast<char*>("DP-1");
    wl_list_init(&output.modes);
    wl_list_init(&other.modes);
    wlr_output_mode native{}, smaller{};
    native.width = 2880; native.height = 1800; native.refresh = 120000;
    smaller.width = 1920; smaller.height = 1080; smaller.refresh = 60001;
    wl_list_insert(&output.modes, &native.link);
    wl_list_insert(&output.modes, &smaller.link);
    output.enabled = true;
    output.width = native.width; output.height = native.height; output.refresh = native.refresh;
    output.current_mode = &native;
    output.scale = 2;
    output.adaptive_sync_supported = true;
    wf::output_state_t state;
    state.source = wf::OUTPUT_IMAGE_SOURCE_SELF;
    state.mode = native;
    state.scale = 2;
    state.position = {30, 50};
    state.hdr = false;
    state.depth = 8;
    auto mirror = state;
    mirror.source = wf::OUTPUT_IMAGE_SOURCE_MIRROR;
    mirror.mirror_from = "eDP-1";
    configuration live{{&output, state}, {&other, mirror}};
    const output_request request{"eDP-1", true, false, false, 1920, 1080, 60001, 30, 50, 0, 2};
    auto target = requested_configuration(live, {request});
    assert(target.at(&output).mode.refresh == 60001);
    assert(!target.at(&output).hdr && target.at(&output).depth == 8);
    assert(target.at(&output).position == state.position);
    assert(target.at(&output).scale == 2);
    assert(target.at(&other).source == wf::OUTPUT_IMAGE_SOURCE_MIRROR);
    assert(target.at(&other).mirror_from == "eDP-1");

    auto rejects = [&] (std::vector<output_request> requests, const char *message)
    {
        try { requested_configuration(live, requests); assert(false); }
        catch (const std::runtime_error& error) { assert(std::string(error.what()).find(message) != std::string::npos); }
    };
    rejects({}, "nonempty");
    rejects({request, request}, "Duplicate");
    auto invalid = request;
    invalid.name = "missing"; rejects({invalid}, "disconnected");
    invalid = request; invalid.width = 123; rejects({invalid}, "not advertised");
    invalid = request; invalid.scale = NAN; rejects({invalid}, "Invalid");
    invalid = request; invalid.transform = 8; rejects({invalid}, "Invalid");
    invalid = request; invalid.refresh = -1; rejects({invalid}, "Invalid");
    invalid = request; invalid.enabled = false; rejects({invalid}, "remain enabled");
    invalid = request; invalid.name = "DP-1"; rejects({invalid}, "mirroring");
    invalid = request; invalid.vrr = true;
    output.adaptive_sync_supported = false; rejects({invalid}, "VRR is not supported");
    output.adaptive_sync_supported = true;

    // HDR needs BT2020/PQ and a renderer that can transform the output; Wayfire
    // only applies it to a 10-bit render format.
    wlr_renderer renderer{};
    renderer.features.output_color_transform = true;
    assert(!hdr_supported(&output));
    auto hdr_request = request;
    hdr_request.hdr = true;
    rejects({hdr_request}, "HDR (BT2020/PQ) is not supported");
    output.supported_primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020;
    output.supported_transfer_functions = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
    assert(!hdr_supported(&output)); // no renderer yet
    output.renderer = &renderer;
    renderer.features.output_color_transform = false;
    assert(!hdr_supported(&output));
    renderer.features.output_color_transform = true;
    assert(hdr_supported(&output));
    auto with_hdr = requested_configuration(live, {hdr_request});
    assert(with_hdr.at(&output).hdr && with_hdr.at(&output).depth == 10);
    hdr_request.hdr = false;
    auto without_hdr = requested_configuration(live, {hdr_request});
    assert(!without_hdr.at(&output).hdr && without_hdr.at(&output).depth == 8);

    // Profiles saved before HDR existed must not switch it off: no request
    // value keeps whatever the output currently has.
    live.at(&output).hdr = true;
    auto legacy = request;
    legacy.hdr.reset();
    auto kept = requested_configuration(live, {legacy});
    assert(kept.at(&output).hdr);
    live.at(&output).hdr = false;

    output_transaction transaction;
    transaction.current = [&] { return live; };
    int calls = 0;
    bool ignore_mode = false, ignore_vrr = false, reject_apply = false, break_rollback = false;
    transaction.apply = [&] (const configuration& config)
    {
        ++calls;
        live = config; // Model Wayfire updating its cache even when hardware rejects a commit.
        const auto& applied = config.at(&output);
        if (break_rollback) return false;
        if (!ignore_mode)
        {
            output.width = applied.mode.width; output.height = applied.mode.height;
            output.refresh = applied.mode.refresh;
        }
        if (!ignore_vrr)
            output.adaptive_sync_status = applied.vrr ? WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED : WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED;
        return !reject_apply;
    };
    transaction.begin({request});
    assert(output.width == 1920 && output.refresh == 60001);
    assert(transaction.previous);
    transaction.revert();
    assert(output.width == 2880 && output.refresh == 120000);
    assert(!transaction.previous);

    invalid = request; invalid.vrr = true;
    transaction.begin({invalid});
    assert(output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED);
    transaction.keep();
    assert(!transaction.previous);
    try { transaction.revert(); assert(false); }
    catch (const std::runtime_error& error)
    { assert(std::string(error.what()).find("already accepted") != std::string::npos); }
    invalid.vrr = false;
    transaction.begin({invalid});
    assert(output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED);
    transaction.revert();
    assert(output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED);

    auto fails = [&] (const output_request& req, const char *message)
    {
        int before = calls;
        try { transaction.begin({req}); assert(false); }
        catch (const std::runtime_error& error) { assert(std::string(error.what()).find(message) != std::string::npos); }
        assert(calls == before + 2); // Failure always attempts rollback.
        assert(!transaction.previous);
    };
    invalid = request; invalid.width = 2880; invalid.height = 1800; invalid.refresh = 120000; invalid.vrr = true;
    ignore_mode = true;
    fails(invalid, "did not apply");
    ignore_mode = false;
    ignore_vrr = true;
    fails(request, "did not apply");
    ignore_vrr = false;
    reject_apply = true;
    fails(request, "Could not restore");
    reject_apply = false;
    break_rollback = true;
    fails(invalid, "Could not restore");
    break_rollback = false;

    // Restore the observed state, not a stale cached mode.
    live.at(&output).mode.width = 999;
    auto observed = observed_configuration(live);
    assert(observed.at(&output).mode.width == output.width);
    live.at(&output).source = wf::OUTPUT_IMAGE_SOURCE_NONE;
    observed = observed_configuration(live);
    assert(observed.at(&output).source == wf::OUTPUT_IMAGE_SOURCE_SELF);
    live = observed;
    transaction.begin({invalid});
    output.adaptive_sync_status = WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED;
    try { transaction.keep(); assert(false); }
    catch (const std::runtime_error&) {}
    assert(!transaction.previous);

    transaction.begin({request});
    live.erase(&other); // Hot-unplug during confirmation must not dereference the old output.
    transaction.revert();
    assert(live.size() == 1);
    transaction.begin({invalid});
    output.name = const_cast<char*>("replacement-output"); // Simulate allocator reuse after hotplug.
    try { transaction.check(); assert(false); }
    catch (const std::runtime_error&) {}
    assert(output.width == invalid.width); // Never restore old connector settings onto its replacement.
    output.name = const_cast<char*>("eDP-1");

    // A enabled/B disabled -> enable B -> unplug A: rollback must not turn B off.
    other.enabled = false;
    other.width = native.width; other.height = native.height; other.refresh = native.refresh;
    other.scale = 2;
    auto disabled = state;
    disabled.source = wf::OUTPUT_IMAGE_SOURCE_NONE;
    live[&other] = disabled;
    auto second = request;
    second.name = "DP-1";
    second.width = native.width; second.height = native.height; second.refresh = native.refresh;
    transaction.apply = [&] (const configuration& config)
    {
        ++calls;
        live = config;
        for (const auto& [out, next] : config)
        {
            out->enabled = next.source == wf::OUTPUT_IMAGE_SOURCE_SELF;
            out->width = next.mode.width; out->height = next.mode.height; out->refresh = next.mode.refresh;
            out->adaptive_sync_status = next.vrr ? WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED : WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED;
        }
        return true;
    };
    transaction.begin({second});
    assert(other.enabled);
    live.erase(&output);
    int before_rollback = calls;
    try { transaction.revert(); assert(false); }
    catch (const std::runtime_error& error)
    { assert(std::string(error.what()).find("disable all remaining") != std::string::npos); }
    assert(calls == before_rollback && other.enabled);
    assert(!transaction.previous);
    // Timeout/disconnect failures must still be reported to a later client request.
    try { transaction.revert(); assert(false); }
    catch (const std::runtime_error&) {}

    // Duplicate advertised modes: the first variant the hardware accepts is used.
    {
        wlr_output dell{};
        dell.name = const_cast<char*>("DP-2");
        wl_list_init(&dell.modes);
        wlr_output_mode slow{}, fast_a{}, fast_b{}, fast_c{};
        slow.width = fast_a.width = fast_b.width = fast_c.width = 3840;
        slow.height = fast_a.height = fast_b.height = fast_c.height = 2160;
        slow.refresh = 60000;
        fast_a.refresh = fast_b.refresh = fast_c.refresh = 120000;
        for (auto *m : {&fast_c, &fast_b, &fast_a, &slow}) wl_list_insert(&dell.modes, &m->link); // slow, a, b, c
        auto first_120 = [&] {
            wlr_output_mode *m;
            wl_list_for_each(m, &dell.modes, link) if (m->refresh == 120000) return m;
            return (wlr_output_mode*)nullptr;
        };
        int tests = 0;
        auto only_b = [&] (wlr_output*, wlr_output_mode *m) { ++tests; return m == &fast_b; };
        assert(prefer_working_mode(&dell, 3840, 2160, 120000, only_b));
        assert(first_120() == &fast_b && tests == 2);
        // Order: slow, b, a, c; the rest of the list keeps its order.
        wlr_output_mode *m; std::vector<wlr_output_mode*> order;
        wl_list_for_each(m, &dell.modes, link) order.push_back(m);
        assert((order == std::vector<wlr_output_mode*>{&slow, &fast_b, &fast_a, &fast_c}));
        tests = 0;
        assert(!prefer_working_mode(&dell, 3840, 2160, 120000, only_b) && tests == 1); // already first
        assert(!prefer_working_mode(&dell, 3840, 2160, 120000, [] (auto, auto) { return false; }));
        assert(first_120() == &fast_b);
        tests = 0;
        assert(!prefer_working_mode(&dell, 3840, 2160, 60000, only_b) && tests == 0); // single mode: no test
        assert(!prefer_working_mode(&dell, 3840, 2160, 120000, {}));
    }

    // All displays off: turn one back on, the built-in panel first.
    {
        wlr_output panel{}, dp{}, hdmi{}, vr{};
        panel.name = const_cast<char*>("eDP-1");
        dp.name = const_cast<char*>("DP-1");
        hdmi.name = const_cast<char*>("HDMI-A-1");
        vr.name = const_cast<char*>("DP-0");
        vr.non_desktop = true;
        for (auto *o : {&panel, &dp, &hdmi, &vr}) wl_list_init(&o->modes);
        wf::output_state_t off, on;
        off.source = wf::OUTPUT_IMAGE_SOURCE_NONE;
        on.source = wf::OUTPUT_IMAGE_SOURCE_SELF;
        assert(fallback_output({{&panel, off}, {&dp, off}, {&hdmi, off}}) == &panel);
        assert(fallback_output({{&dp, off}, {&hdmi, off}, {&vr, off}}) == &dp);  // by name; never non-desktop
        assert(fallback_output({{&panel, off}, {&dp, on}}) == nullptr);
        assert(fallback_output({{&vr, off}}) == nullptr);
        assert(fallback_output({}) == nullptr);
        auto mirrored = off;
        mirrored.source = wf::OUTPUT_IMAGE_SOURCE_MIRROR;
        assert(fallback_output({{&panel, off}, {&dp, mirrored}}) == &panel);
    }
    std::cout << "output config validation, apply, VRR, mismatch, rollback, mode variants and fallback passed\n";
}
