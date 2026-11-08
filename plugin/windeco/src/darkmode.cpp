#include "darkmode.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#include <gio/gio.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <wayfire/core.hpp>
#include <wayland-server-core.h>

namespace windeco
{
namespace
{
constexpr const char *PORTAL_NAME  = "org.freedesktop.portal.Desktop";
constexpr const char *PORTAL_PATH  = "/org/freedesktop/portal/desktop";
constexpr const char *PORTAL_IFACE = "org.freedesktop.portal.Settings";
constexpr const char *XFCONF_NAME  = "org.xfce.Xfconf";
constexpr const char *XFCONF_PATH  = "/org/xfce/Xfconf";

/* Everything below the "worker" marker is only touched from the worker thread,
 * except for the atomics. */
std::atomic<bool> result_dark{false};
bool delivered_dark = false;
std::function<void(bool)> callback;

std::thread worker;
GMainContext *ctx = nullptr;
GMainLoop *loop   = nullptr;
int event_fd = -1;
wl_event_source *event_source = nullptr;

/* worker state */
int portal_scheme = 0; // 0: no preference/unknown, 1: dark, 2: light
std::string xfce_theme; // empty if unknown
bool ini_dark = false; // gtk settings.ini fallback

bool contains_dark(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [] (unsigned char c) { return std::tolower(c); });
    return s.find("dark") != std::string::npos;
}

void publish()
{
    bool dark;
    if (portal_scheme == 1)
    {
        dark = true;
    } else if (portal_scheme == 2)
    {
        dark = false;
    } else if (!xfce_theme.empty())
    {
        dark = contains_dark(xfce_theme);
    } else
    {
        dark = ini_dark;
    }

    if (dark != result_dark.exchange(dark))
    {
        uint64_t one = 1;
        (void)!write(event_fd, &one, sizeof(one));
    }
}

/** Strip nested variants ("v" in "v" ...). */
GVariant *unbox(GVariant *v)
{
    GVariant *cur = g_variant_ref(v);
    while (g_variant_is_of_type(cur, G_VARIANT_TYPE_VARIANT))
    {
        GVariant *inner = g_variant_get_variant(cur);
        g_variant_unref(cur);
        cur = inner;
    }

    return cur;
}

void set_portal_value(GVariant *value)
{
    GVariant *v = unbox(value);
    portal_scheme = g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32) ? (int)g_variant_get_uint32(v) : 0;
    g_variant_unref(v);
    publish();
}

void set_xfconf_value(GVariant *value)
{
    GVariant *v = unbox(value);
    xfce_theme = g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) ? g_variant_get_string(v, nullptr) : "";
    g_variant_unref(v);
    publish();
}

void on_portal_read(GObject *src, GAsyncResult *res, gpointer)
{
    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (!reply)
    {
        g_error_free(err);
        return;
    }

    GVariant *value = nullptr;
    g_variant_get(reply, "(v)", &value);
    set_portal_value(value);
    g_variant_unref(value);
    g_variant_unref(reply);
}

void on_xfconf_read(GObject *src, GAsyncResult *res, gpointer)
{
    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (!reply)
    {
        g_error_free(err);
        return;
    }

    GVariant *value = nullptr;
    g_variant_get(reply, "(v)", &value);
    set_xfconf_value(value);
    g_variant_unref(value);
    g_variant_unref(reply);
}

void on_portal_appeared(GDBusConnection *conn, const gchar*, const gchar*, gpointer)
{
    g_dbus_connection_call(conn, PORTAL_NAME, PORTAL_PATH, PORTAL_IFACE, "ReadOne",
        g_variant_new("(ss)", "org.freedesktop.appearance", "color-scheme"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr, on_portal_read, nullptr);
}

void on_portal_vanished(GDBusConnection*, const gchar*, gpointer)
{
    portal_scheme = 0;
    publish();
}

void on_xfconf_appeared(GDBusConnection *conn, const gchar*, const gchar*, gpointer)
{
    g_dbus_connection_call(conn, XFCONF_NAME, XFCONF_PATH, XFCONF_NAME, "GetProperty",
        g_variant_new("(ss)", "xsettings", "/Net/ThemeName"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr, on_xfconf_read, nullptr);
}

void on_xfconf_vanished(GDBusConnection*, const gchar*, gpointer)
{
    xfce_theme.clear();
    publish();
}

void on_portal_changed(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*,
    GVariant *params, gpointer)
{
    const gchar *ns, *key;
    GVariant *value;
    g_variant_get(params, "(&s&sv)", &ns, &key, &value);
    if (!g_strcmp0(ns, "org.freedesktop.appearance") && !g_strcmp0(key, "color-scheme"))
    {
        set_portal_value(value);
    }

    g_variant_unref(value);
}

void on_xfconf_changed(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*,
    GVariant *params, gpointer)
{
    const gchar *channel, *prop;
    GVariant *value;
    g_variant_get(params, "(&s&sv)", &channel, &prop, &value);
    if (!g_strcmp0(channel, "xsettings") && !g_strcmp0(prop, "/Net/ThemeName"))
    {
        set_xfconf_value(value);
    }

    g_variant_unref(value);
}

void worker_main()
{
    g_main_context_push_thread_default(ctx);

    GError *err = nullptr;
    GDBusConnection *conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    guint subs[2]    = {0, 0};
    guint watches[2] = {0, 0};
    if (conn)
    {
        subs[0] = g_dbus_connection_signal_subscribe(conn, PORTAL_NAME, PORTAL_IFACE, "SettingChanged",
            PORTAL_PATH, "org.freedesktop.appearance", G_DBUS_SIGNAL_FLAGS_NONE,
            on_portal_changed, nullptr, nullptr);
        subs[1] = g_dbus_connection_signal_subscribe(conn, XFCONF_NAME, XFCONF_NAME, "PropertyChanged",
            XFCONF_PATH, "xsettings", G_DBUS_SIGNAL_FLAGS_NONE, on_xfconf_changed, nullptr, nullptr);
        watches[0] = g_bus_watch_name_on_connection(conn, PORTAL_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
            on_portal_appeared, on_portal_vanished, nullptr, nullptr);
        watches[1] = g_bus_watch_name_on_connection(conn, XFCONF_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
            on_xfconf_appeared, on_xfconf_vanished, nullptr, nullptr);
    } else if (err)
    {
        g_error_free(err);
    }

    g_main_loop_run(loop);

    if (conn)
    {
        for (auto w : watches)
        {
            g_bus_unwatch_name(w);
        }

        for (auto s : subs)
        {
            g_dbus_connection_signal_unsubscribe(conn, s);
        }

        g_object_unref(conn);
    }

    /* Run pending callbacks/destroy notifies before the context goes away. */
    while (g_main_context_iteration(ctx, FALSE))
    {}

    g_main_context_pop_thread_default(ctx);
}

/** gtk-3.0/4.0 settings.ini: prefer-dark flag or a dark theme name. */
bool read_settings_ini()
{
    const char *home = getenv("HOME");
    const char *xdg  = getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? xdg : (home ? std::string(home) + "/.config" : "");
    for (auto file : {"/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini"})
    {
        std::ifstream in(base + file);
        if (!in)
        {
            continue;
        }

        bool dark = false;
        std::string line;
        while (std::getline(in, line))
        {
            auto eq = line.find('=');
            if (eq == std::string::npos)
            {
                continue;
            }

            auto key = line.substr(0, eq);
            auto val = line.substr(eq + 1);
            key.erase(std::remove_if(key.begin(), key.end(), ::isspace), key.end());
            val.erase(std::remove_if(val.begin(), val.end(), ::isspace), val.end());
            if ((key == "gtk-application-prefer-dark-theme") && ((val == "true") || (val == "1")))
            {
                dark = true;
            }

            if ((key == "gtk-theme-name") && contains_dark(val))
            {
                dark = true;
            }
        }

        return dark;
    }

    return false;
}

int on_event(int fd, uint32_t, void*)
{
    uint64_t value;
    (void)!read(fd, &value, sizeof(value));
    bool dark = result_dark.load();
    if ((dark != delivered_dark) && callback)
    {
        delivered_dark = dark;
        callback(dark);
    }

    return 0;
}

gboolean quit_loop(gpointer)
{
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}
}

void darkmode_start(std::function<void(bool)> on_change)
{
    if (worker.joinable())
    {
        return;
    }

    callback = std::move(on_change);
    ini_dark = read_settings_ini();
    portal_scheme = 0;
    xfce_theme.clear();
    result_dark    = ini_dark;
    delivered_dark = ini_dark;

    event_fd     = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    event_source = wl_event_loop_add_fd(wf::get_core().ev_loop, event_fd, WL_EVENT_READABLE, on_event, nullptr);

    ctx  = g_main_context_new();
    loop = g_main_loop_new(ctx, FALSE);
    worker = std::thread(worker_main);
}

void darkmode_stop()
{
    if (!worker.joinable())
    {
        return;
    }

    /* Queued on the worker's context, so it works even if the loop has not started yet. */
    g_main_context_invoke(ctx, quit_loop, nullptr);
    worker.join();

    g_main_loop_unref(loop);
    g_main_context_unref(ctx);
    loop = nullptr;
    ctx  = nullptr;

    wl_event_source_remove(event_source);
    event_source = nullptr;
    close(event_fd);
    event_fd = -1;
    callback = nullptr;
}

bool darkmode_is_dark()
{
    return delivered_dark;
}
}
