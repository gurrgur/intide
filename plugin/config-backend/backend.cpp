/* INI watcher adapted from Wayfire's default-config-backend.cpp.
 * Copyright (c) 2018 Iliya Bozhinov. MIT; see LICENSE.wayfire.
 */
#include "policy.hpp"
#include <wayfire/config-backend.hpp>
#include <wayfire/core.hpp>
#include <wayfire/debug.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/signal-definitions.hpp>
#include <wayfire/util.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sys/inotify.h>
#include <unistd.h>
#include <climits>
#include <cstdlib>
#include <stdexcept>
#include <sstream>

namespace wfde
{
class managed_ini_t : public wf::config_backend_t
{
    wf::config::config_manager_t *manager = nullptr;
    std::string config_file, config_dir;
    int inotify_fd = -1, file_watch = -1;
    wl_event_source *inotify_source = nullptr;
    wf::wl_timer<false> reload_timer;
    wf::option_wrapper_t<int> reload_delay;

    std::vector<std::string> get_xml_dirs() const override
    {
        std::vector<std::string> dirs{WFDE_METADATA_DIR};
        if (dirs.front() != WFDE_STOCK_METADATA_DIR)
        {
            dirs.push_back(WFDE_STOCK_METADATA_DIR);
        }

        return dirs;
    }

    void watch_file()
    {
        if (file_watch >= 0)
        {
            inotify_rm_watch(inotify_fd, file_watch);
        }

        file_watch = inotify_add_watch(inotify_fd, config_file.c_str(), IN_CLOSE_WRITE);
    }

    static int updated(int fd, uint32_t mask, void *data)
    {
        if (!(mask & WL_EVENT_READABLE))
        {
            return 0;
        }

        auto self = static_cast<managed_ini_t*>(data);
        alignas(inotify_event) char buffer[sizeof(inotify_event) + NAME_MAX + 1];
        auto len = read(fd, buffer, sizeof(buffer));
        bool changed = false;
        for (ssize_t offset = 0; offset < len;)
        {
            auto event = reinterpret_cast<inotify_event*>(buffer + offset);
            changed |= event->wd == self->file_watch && (event->mask & IN_CLOSE_WRITE);
            if (event->len && std::filesystem::path(self->config_file).filename() == event->name)
            {
                self->watch_file();
                changed = true;
            }

            offset += sizeof(inotify_event) + event->len;
        }

        if (changed)
        {
            self->reload_timer.set_timeout(std::max(0, self->reload_delay.value()), [self] ()
            {
                self->reload_config(*self->manager);
                wf::reload_config_signal event;
                wf::get_core().emit(&event);
            });
        }

        return 0;
    }

  public:
    ~managed_ini_t() override
    {
        reload_timer.disconnect();
        if (inotify_source)
        {
            wl_event_source_remove(inotify_source);
        }

        if (inotify_fd >= 0)
        {
            close(inotify_fd);
        }
    }

    void init(wl_display *display, wf::config::config_manager_t& config,
        const std::string& path) override
    {
        // The launcher owns profile selection; no environment/default-profile fallback.
        if (path.empty())
        {
            throw std::runtime_error("WFDE backend requires an explicit -c profile");
        }

        // Wayfire searches this before XDG plugin-manager paths. Check every ID so
        // a missing packaged module cannot silently fall through to a user copy.
        std::istringstream plugins(managed_plugins);
        for (std::string name; plugins >> name;)
        {
            auto module = std::filesystem::path(WFDE_PLUGIN_DIR) / ("lib" + name + ".so");
            if (!std::filesystem::is_regular_file(module))
            {
                LOGE("Missing managed Wayfire module: ", module.string());
                throw std::runtime_error("Missing managed Wayfire module: " + module.string());
            }
        }

        if (setenv("WAYFIRE_PLUGIN_PATH", WFDE_PLUGIN_DIR, 1) != 0)
        {
            throw std::runtime_error("Cannot set managed Wayfire module path");
        }

        manager = &config;
        config_file = std::filesystem::absolute(path).string();
        config_dir = std::filesystem::path(config_file).parent_path().string();
        if (setenv("WAYFIRE_CONFIG_FILE", config_file.c_str(), 1) != 0)
        {
            throw std::runtime_error("Cannot export WFDE config profile");
        }

        LOGI("WFDE managed config file: ", config_file);

        config = wf::config::build_configuration(get_xml_dirs(), WFDE_SYSTEM_DEFAULTS, "");
        install_policy(config);
        if (!reload_config(config))
        {
            LOGE("Cannot load initial WFDE config profile: ", config_file);
            throw std::runtime_error("Cannot load initial WFDE config profile: " + config_file);
        }

        reload_delay.load_option("workarounds/config_reload_delay");

        inotify_fd = inotify_init1(IN_CLOEXEC);
        if (inotify_fd < 0 || inotify_add_watch(inotify_fd, config_dir.c_str(),
            IN_CREATE | IN_MOVED_TO) < 0)
        {
            throw std::runtime_error("Cannot watch WFDE config directory");
        }

        watch_file();
        inotify_source = wl_event_loop_add_fd(wl_display_get_event_loop(display),
            inotify_fd, WL_EVENT_READABLE, updated, this);
        if (!inotify_source)
        {
            throw std::runtime_error("Cannot register WFDE config watcher");
        }
    }

    bool reload_config_metadata(wf::config::config_manager_t& config) override
    {
        verify_policy(config);
        auto metadata = wf::config::build_configuration(get_xml_dirs(), "", "");
        merge_metadata(config, metadata);
        return reload_config(config);
    }

    bool reload_config(wf::config::config_manager_t& config) override
    {
        verify_policy(config);
        if (std::ifstream profile{config_file})
        {
            for (auto& edit : ignored_policy_edits(profile))
            {
                LOGW("WFDE manages ", edit.substr(edit.find(' ') + 1), " (", config_file, ":",
                    edit.substr(0, edit.find(':')), "); this edit is ignored. To turn off what a plugin "
                    "does, use its own options instead, e.g. [kinetic] enabled_for = none.");
            }
        }

        if (!wf::config::load_configuration_options_from_file(config, config_file))
        {
            LOGE("Cannot reload WFDE config profile: ", config_file);
            return false;
        }

        return true;
    }
};
}

DECLARE_WAYFIRE_CONFIG_BACKEND(wfde::managed_ini_t);
