#include "policy.hpp"
#include <cassert>
#include <iostream>
#include <sstream>
#include <vector>

using namespace wf::config;

int main()
{
    config_manager_t config;
    wfde::install_policy(config); // Also covers missing sections/options.
    auto plugins = config.get_option("core/plugins");
    int callbacks = 0;
    option_base_t::updated_callback_t changed = [&] { ++callbacks; };
    auto rejected = [&] (const std::shared_ptr<option_base_t>& option)
    {
        option->add_updated_handler(&changed);
        assert(!option->set_value_str("wfde ipc ipc-rules cube"));
        assert(!option->set_value_str(""));
        assert(!option->set_default_value_str("cube"));
        option->reset_to_default();
        assert(option->get_value_str() == wfde::managed_plugins);
        assert(option->get_default_value_str() == wfde::managed_plugins);
        assert(callbacks == 0);
        option->rem_updated_handler(&changed);
    };
    rejected(plugins);
    rejected(plugins->clone_option());
    rejected(config.get_section("core")->clone_with_name("copy")->get_option("plugins"));
    assert(plugins->set_value_str(wfde::managed_plugins));
    assert(plugins->set_default_value_str(wfde::managed_plugins));
    assert(callbacks == 0);

    auto reload = config.get_option("workarounds/auto_reload_config");
    reload->add_updated_handler(&changed);
    assert(!reload->set_value_str("false"));
    assert(!reload->set_default_value_str("false"));
    reload->reset_to_default();
    assert(reload->get_value_str() == "true");
    assert(callbacks == 0);

    auto ordinary = std::make_shared<option_t<int>>("vwidth", 3);
    config.get_section("core")->register_new_option(ordinary);
    int ordinary_callbacks = 0;
    option_base_t::updated_callback_t ordinary_changed = [&] { ++ordinary_callbacks; };
    ordinary->add_updated_handler(&ordinary_changed);
    load_configuration_options_from_string(config,
        "[core]\nplugins = cube\nvwidth = 5\n[workarounds]\nauto_reload_config = false\n");
    assert(ordinary->get_value() == 5);
    assert(ordinary_callbacks == 1);
    rejected(plugins);
    load_configuration_options_from_string(config, "[core]\nvwidth = 7\n");
    assert(ordinary->get_value() == 7);
    assert(ordinary_callbacks == 2);
    rejected(plugins); // Missing managed keys reset to canonical, never stock XML defaults.
    load_configuration_options_from_string(config, "[core]\nplugins = cube\n");
    assert(ordinary->get_value() == 3);
    assert(ordinary_callbacks == 3);

    config_manager_t metadata;
    auto section = std::make_shared<section_t>("core");
    section->register_new_option(std::make_shared<option_t<std::string>>("plugins", "cube"));
    section->register_new_option(std::make_shared<option_t<int>>("vwidth", 1));
    section->register_new_option(std::make_shared<option_t<int>>("new_option", 42));
    metadata.merge_section(section);
    wfde::merge_metadata(config, metadata);
    wfde::merge_metadata(config, metadata);
    assert(config.get_option("core/plugins") == plugins);
    assert(config.get_option("core/vwidth") == ordinary);
    assert(ordinary->get_value() == 3);
    assert(ordinary_callbacks == 3);
    assert(config.get_option<int>("core/new_option")->get_value() == 42);
    rejected(config.get_option("core/plugins"));

    // Upserts into a section dispatch the existing guard's virtual setter.
    config.merge_section(section);
    assert(config.get_option("core/plugins") == plugins);
    rejected(plugins);

    // A replacing register_new_option is not an allowed reload; fail closed.
    config.get_section("core")->register_new_option(
        std::make_shared<option_t<std::string>>("plugins", "cube"));
    bool failed_closed = false;
    try { wfde::verify_policy(config); } catch (const std::runtime_error&) { failed_closed = true; }
    assert(failed_closed);

    // Explain edits wf-config only reports as "invalid option value!".
    {
        std::istringstream profile(std::string("# comment\n[core]\nplugins = ") + wfde::managed_plugins +
            "\nvwidth = 3\n[workarounds]\nauto_reload_config = true\n");
        assert(wfde::ignored_policy_edits(profile).empty());
        std::string fewer = wfde::managed_plugins;
        fewer = fewer.substr(0, fewer.rfind(' '));
        std::istringstream edited("[core] # x\n  plugins   =   " + fewer + "\n[workarounds]\nauto_reload_config = FALSE\n"
            "[other]\nplugins = cube\n");
        auto edits = wfde::ignored_policy_edits(edited);
        assert((edits == std::vector<std::string>{"2: core/plugins", "4: workarounds/auto_reload_config"}));
        std::istringstream spaced(std::string("[core]\nplugins =   ") + wfde::managed_plugins + "  \n");
        assert(wfde::ignored_policy_edits(spaced).empty());
    }
    std::cout << "Managed policy rejects mutations before callbacks; normal reload stays live\n";
}
