#pragma once

#include <wayfire/output-layout.hpp>
#include <wayfire/nonstd/wlroots-full.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace wfde
{
using configuration = wf::output_configuration_t;

// Wayfire's cached mode/VRR can differ from hardware after a failed commit.
inline configuration observed_configuration(configuration config)
{
    for (auto& [output, state] : config)
    {
        if (state.source == wf::OUTPUT_IMAGE_SOURCE_SELF || state.source == wf::OUTPUT_IMAGE_SOURCE_NONE)
        {
            state.source = output->enabled ? wf::OUTPUT_IMAGE_SOURCE_SELF : wf::OUTPUT_IMAGE_SOURCE_NONE;
            if (!output->enabled) continue;
            state.mode.width = output->width;
            state.mode.height = output->height;
            state.mode.refresh = output->refresh;
            state.uses_custom_mode = !output->current_mode;
            state.scale = output->scale;
            state.transform = output->transform;
            state.vrr = output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
        }
    }

    return config;
}

inline bool hardware_matches(const configuration& config)
{
    for (const auto& [output, state] : config)
    {
        if (state.source == wf::OUTPUT_IMAGE_SOURCE_NONE)
        {
            if (output->enabled) return false;
        } else if (state.source == wf::OUTPUT_IMAGE_SOURCE_SELF)
        {
            if (!output->enabled || output->width != state.mode.width || output->height != state.mode.height ||
                output->refresh != state.mode.refresh || std::abs(output->scale - state.scale) > 0.001 ||
                output->transform != state.transform ||
                (output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) != state.vrr)
            {
                return false;
            }
        }
    }

    return true;
}

struct output_request
{
    std::string name;
    bool enabled, vrr;
    // Disengaged by saved profiles written before HDR existed: keep the
    // output's current setting instead of silently switching HDR off.
    std::optional<bool> hdr;
    int width, height, refresh, x, y, transform;
    double scale;
};

// Same checks Wayfire's apply_hdr() makes before it sets an ST2084 PQ image
// description; failing them silently would leave the toggle looking applied.
inline bool hdr_supported(const wlr_output *output)
{
    return (output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) &&
           (output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) &&
           output->renderer && output->renderer->features.output_color_transform;
}

inline bool is_internal_output(const wlr_output *output)
{
    const std::string name = output->name ? output->name : "";
    for (auto prefix : {"eDP", "LVDS", "DSI"})
        if (name.rfind(prefix, 0) == 0) return true;
    return false;
}

// A profile can leave every connected display off, e.g. the laptop panel is
// disabled for a docked setup and the external monitor is gone at login.
// Returns the display to turn back on (the built-in panel first), or nullptr
// if one is already on or nothing usable is connected.
inline wlr_output *fallback_output(const configuration& config)
{
    wlr_output *pick = nullptr;
    for (const auto& [output, state] : config)
    {
        if (state.source == wf::OUTPUT_IMAGE_SOURCE_SELF) return nullptr;
        if (output->non_desktop) continue;
        if (!pick || (is_internal_output(output) && !is_internal_output(pick)) ||
            (is_internal_output(output) == is_internal_output(pick) &&
             std::string(output->name) < std::string(pick->name)))
            pick = output;
    }
    return pick;
}

// Some monitors advertise the same size and refresh rate more than once, with
// different timings (one variant may need more link bandwidth than the cable or
// port provides). Wayfire always uses the first match, so move the first variant
// the hardware accepts to the front. Returns whether the order changed.
using mode_tester = std::function<bool(wlr_output*, wlr_output_mode*)>;

inline bool prefer_working_mode(wlr_output *output, int width, int height, int refresh, const mode_tester& works)
{
    std::vector<wlr_output_mode*> matches;
    wlr_output_mode *mode;
    wl_list_for_each(mode, &output->modes, link)
    {
        if (mode->width == width && mode->height == height && mode->refresh == refresh) matches.push_back(mode);
    }
    if (matches.size() < 2 || !works) return false;
    for (auto candidate : matches)
    {
        if (!works(output, candidate)) continue;
        if (candidate == matches.front()) return false;
        wl_list_remove(&candidate->link);
        wl_list_insert(matches.front()->link.prev, &candidate->link);
        return true;
    }
    return false;
}

// Test-only atomic commit: nothing changes on screen.
inline bool hardware_accepts_mode(wlr_output *output, wlr_output_mode *mode)
{
    wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    wlr_output_state_set_mode(&state, mode);
    const bool ok = wlr_output_test_state(output, &state);
    wlr_output_state_finish(&state);
    return ok;
}

inline configuration requested_configuration(const configuration& current, const std::vector<output_request>& requests,
    const mode_tester& works = {})
{
    if (requests.empty()) throw std::runtime_error("outputs must be a nonempty array");
    auto result = current;
    std::set<std::string> names;
    for (const auto& item : requests)
    {
        const auto& name = item.name;
        if (!names.insert(name).second) throw std::runtime_error("Duplicate output: " + name);
        auto entry = std::find_if(result.begin(), result.end(), [&] (const auto& pair)
        {
            return name == pair.first->name;
        });
        if (entry == result.end()) throw std::runtime_error("Output disconnected: " + name);
        auto& [output, state] = *entry;
        if (state.source == wf::OUTPUT_IMAGE_SOURCE_MIRROR || state.source == wf::OUTPUT_IMAGE_SOURCE_DPMS)
            throw std::runtime_error("Wake or stop mirroring this output before editing it: " + name);
        if (!std::isfinite(item.scale) || item.scale < 0.25 || item.scale > 8 ||
            item.transform < 0 || item.transform > 7 || std::abs((int64_t)item.x) > 1000000 ||
            std::abs((int64_t)item.y) > 1000000 || item.width <= 0 || item.height <= 0 || item.refresh <= 0)
            throw std::runtime_error("Invalid mode, scale, transform or position");
        state.source = item.enabled ? wf::OUTPUT_IMAGE_SOURCE_SELF : wf::OUTPUT_IMAGE_SOURCE_NONE;
        if (state.source == wf::OUTPUT_IMAGE_SOURCE_NONE) continue;
        const int width = item.width, height = item.height, refresh = item.refresh;
        prefer_working_mode(output, width, height, refresh, works);
        wlr_output_mode *mode;
        bool found = false;
        wl_list_for_each(mode, &output->modes, link)
        {
            if (mode->width == width && mode->height == height && mode->refresh == refresh)
            {
                state.mode = *mode;
                state.uses_custom_mode = false;
                found = true;
                break;
            }
        }
        // An existing custom mode may be retained, but clients cannot invent modes.
        if (!found && (width != output->width || height != output->height || refresh != output->refresh))
            throw std::runtime_error("Mode is not advertised by output: " + name);
        state.vrr = item.vrr;
        if (state.vrr && !output->adaptive_sync_supported &&
            output->adaptive_sync_status != WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED)
            throw std::runtime_error("VRR is not supported by this output/backend: " + name);
        if (item.hdr)
        {
            state.hdr = *item.hdr;
            if (state.hdr && !hdr_supported(output))
                throw std::runtime_error("HDR (BT2020/PQ) is not supported by this display or renderer: " + name);
            // Wayfire applies HDR to a 10-bit render format; an 8-bit one would band.
            if (state.hdr) state.depth = 10;
        }
        state.position = {item.x, item.y};
        state.scale = item.scale;
        state.transform = static_cast<wl_output_transform>(item.transform);
    }

    if (std::none_of(result.begin(), result.end(), [] (const auto& pair)
        { return pair.second.source == wf::OUTPUT_IMAGE_SOURCE_SELF; }))
        throw std::runtime_error("At least one display must remain enabled");
    return result;
}

// Retain the full native state, including custom modes/HDR/mirroring, for rollback.
class output_transaction
{
  public:
    std::optional<configuration> previous, requested;
    std::string rollback_error;
    bool accepted = false;
    std::map<wlr_output*, std::string> names;
    std::function<configuration()> current;
    std::function<bool(const configuration&)> apply;
    mode_tester test_mode;

    void revert()
    {
        if (!previous)
        {
            if (!rollback_error.empty()) throw std::runtime_error(rollback_error);
            if (accepted) throw std::runtime_error("Preview was already accepted; rollback is no longer available");
            return;
        }
        auto restore = *previous;
        const auto present = current();
        // Never dereference disconnected outputs or disable newly connected ones.
        for (auto it = restore.begin(); it != restore.end();)
            if (!present.count(it->first) || names.at(it->first) != it->first->name)
                it = restore.erase(it);
            else ++it;
        for (const auto& [output, state] : present)
            if (!restore.count(output)) restore[output] = state;
        if (std::none_of(restore.begin(), restore.end(), [] (const auto& pair)
            { return pair.second.source == wf::OUTPUT_IMAGE_SOURCE_SELF; }))
        {
            previous.reset();
            requested.reset();
            rollback_error = "Previous display disconnected; refusing rollback that would disable all remaining displays";
            throw std::runtime_error(rollback_error);
        }
        bool ok = apply(restore) && hardware_matches(restore);
        previous.reset();
        requested.reset();
        if (!ok)
        {
            rollback_error = "Could not restore previous display settings; check connected displays";
            throw std::runtime_error(rollback_error);
        }
    }

    void begin(const std::vector<output_request>& data)
    {
        if (previous) throw std::runtime_error("A display confirmation is already pending");
        auto before = observed_configuration(current());
        auto target = requested_configuration(before, data, test_mode);
        rollback_error.clear();
        accepted = false;
        names.clear();
        for (const auto& [output, state] : before) names[output] = output->name;
        previous = before;
        requested = target;
        if (!apply(target) || !hardware_matches(target))
        {
            revert();
            throw std::runtime_error("Compositor/backend did not apply requested display settings (mode or VRR); previous settings restored");
        }
    }

    void check()
    {
        if (!rollback_error.empty()) throw std::runtime_error(rollback_error);
        if (!requested) throw std::runtime_error("Display preview expired; apply again");
        const auto present = current();
        if (present.size() != requested->size() || std::any_of(requested->begin(), requested->end(),
            [&] (const auto& pair)
            {
                const auto found = present.find(pair.first);
                return found == present.end() || names.at(pair.first) != pair.first->name ||
                    found->second.source != pair.second.source ||
                    (!pair.second.position.is_automatic_position() &&
                     !(found->second.position == pair.second.position));
            }) || !hardware_matches(*requested))
        {
            revert();
            throw std::runtime_error("Display settings changed or were rejected; previous settings restored");
        }
    }

    void keep()
    {
        check();
        previous.reset();
        requested.reset();
        accepted = true;
    }
};
}
