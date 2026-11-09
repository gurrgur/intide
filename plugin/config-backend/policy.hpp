#pragma once

#include <wayfire/config/config-manager.hpp>
#include <wayfire/config/file.hpp>
#include "managed-policy.hpp"
#include <stdexcept>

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
