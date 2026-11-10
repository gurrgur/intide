#pragma once

#include <wayfire/config/config-manager.hpp>
#include <wayfire/config/file.hpp>
#include "managed-policy.hpp"
#include <algorithm>
#include <cctype>
#include <istream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace wfde
{
// Guard INI/IPC string setters before notification; trusted native typed setters are not a sandbox.
template<class T>
class fixed_option_t final : public wf::config::option_t<T>
{
  public:
    fixed_option_t(const std::string& name, const T& value) :
        wf::config::option_t<T>(name, value)
    {}

    bool set_value_str(const std::string& text) override
    {
        auto parsed = wf::option_type::from_string<T>(text);
        return parsed && *parsed == this->get_value();
    }

    bool set_default_value_str(const std::string& text) override
    {
        return set_value_str(text);
    }

    void reset_to_default() override
    {}

    std::shared_ptr<wf::config::option_base_t> clone_option() const override
    {
        auto clone = std::make_shared<fixed_option_t>(this->get_name(), this->get_value());
        this->init_clone(*clone);
        return clone;
    }
};

template<class T>
inline void install_fixed(wf::config::config_manager_t& config,
    const std::string& section_name, const std::string& name, const T& value)
{
    auto section = config.get_section(section_name);
    if (!section)
    {
        section = std::make_shared<wf::config::section_t>(section_name);
        config.merge_section(section);
    }

    section->register_new_option(std::make_shared<fixed_option_t<T>>(name, value));
}

inline void install_policy(wf::config::config_manager_t& config)
{
    if (std::string(managed_plugins).empty())
    {
        throw std::runtime_error("Empty WFDE plugin policy");
    }

    install_fixed(config, "core", "plugins", std::string(managed_plugins));
    // Settings and DisplayPreview require the profile watcher throughout the session.
    install_fixed(config, "workarounds", "auto_reload_config", true);
}

/* Lines of a profile that try to change a WFDE-owned option. wf-config rejects them with
 * only "invalid option value!"; these explain why (shown as "line: section/key"). */
inline std::vector<std::string> ignored_policy_edits(std::istream& ini)
{
    auto trim = [] (std::string s)
    {
        s.erase(0, s.find_first_not_of(" \t\r"));
        s.erase(s.find_last_not_of(" \t\r") + 1);
        return s;
    };
    auto words = [] (const std::string& s)
    {
        std::istringstream in(s);
        std::string out, word;
        while (in >> word) out += (out.empty() ? "" : " ") + word;
        return out;
    };

    std::vector<std::string> edits;
    std::string section, line;
    for (int number = 1; std::getline(ini, line); number++)
    {
        auto text = trim(line);
        if (text.empty() || (text[0] == '#') || (text[0] == ';')) continue;
        if (text[0] == '[')
        {
            auto end = text.find(']');
            section = trim(text.substr(1, end == std::string::npos ? std::string::npos : end - 1));
            continue;
        }

        auto eq = text.find('=');
        if (eq == std::string::npos) continue;
        auto key = trim(text.substr(0, eq)), value = trim(text.substr(eq + 1));
        bool changed = false;
        if ((section == "core") && (key == "plugins"))
        {
            changed = words(value) != words(managed_plugins);
        } else if ((section == "workarounds") && (key == "auto_reload_config"))
        {
            std::transform(value.begin(), value.end(), value.begin(), ::tolower);
            changed = (value != "true") && (value != "1");
        }

        if (changed) edits.push_back(std::to_string(number) + ": " + section + "/" + key);
    }

    return edits;
}

inline void verify_policy(const wf::config::config_manager_t& config)
{
    auto plugins = std::dynamic_pointer_cast<fixed_option_t<std::string>>(
        config.get_option("core/plugins"));
    auto reload = std::dynamic_pointer_cast<fixed_option_t<bool>>(
        config.get_option("workarounds/auto_reload_config"));
    if (!plugins || plugins->get_value() != managed_plugins || !reload || !reload->get_value())
    {
        throw std::runtime_error("WFDE managed options were replaced");
    }
}

// Merge only missing metadata. Never upsert an active option or strip its guard/callbacks.
inline void merge_metadata(wf::config::config_manager_t& config,
    const wf::config::config_manager_t& metadata)
{
    for (auto& incoming : metadata.get_all_sections())
    {
        auto section = config.get_section(incoming->get_name());
        if (!section)
        {
            config.merge_section(incoming);
            continue;
        }

        for (auto& option : incoming->get_registered_options())
        {
            if (!section->get_option_or(option->get_name()))
            {
                section->register_new_option(option);
            }
        }
    }

    verify_policy(config);
}
}
