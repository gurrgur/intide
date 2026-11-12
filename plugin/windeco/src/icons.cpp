#include "icons.hpp"
#include "../../common/background-jobs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <vector>
#include <climits>
#include <cstdint>

#include <librsvg/rsvg.h>
#include <mutex>

namespace fs = std::filesystem;

namespace windeco
{
namespace
{
std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [] (unsigned char c) { return std::tolower(c); });
    return s;
}

std::string trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
}

bool ends_with(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::vector<std::string> data_dirs()
{
    std::vector<std::string> dirs;
    const char *home = getenv("HOME");
    const char *xdg_data_home = getenv("XDG_DATA_HOME");
    if (xdg_data_home && *xdg_data_home)
    {
        dirs.push_back(xdg_data_home);
    } else if (home)
    {
        dirs.push_back(std::string(home) + "/.local/share");
    }

    const char *xdg_data_dirs = getenv("XDG_DATA_DIRS");
    std::string list = (xdg_data_dirs && *xdg_data_dirs) ? xdg_data_dirs : "/usr/local/share:/usr/share";
    size_t start = 0;
    while (start <= list.size())
    {
        size_t end = list.find(':', start);
        if (end == std::string::npos)
        {
            end = list.size();
        }

        auto d = list.substr(start, end - start);
        if (!d.empty())
        {
            dirs.push_back(d);
        }

        start = end + 1;
    }

    if (home)
    {
        dirs.push_back(std::string(home) + "/.local/share/flatpak/exports/share");
    }

    dirs.push_back("/var/lib/flatpak/exports/share");
    dirs.push_back("/usr/share");

    std::vector<std::string> unique;
    for (auto& d : dirs)
    {
        if (std::find(unique.begin(), unique.end(), d) == unique.end())
        {
            unique.push_back(d);
        }
    }

    return unique;
}

/** Read key=value pairs of the [Desktop Entry] group. */
std::map<std::string, std::string> read_desktop_entry(const std::string& path)
{
    std::map<std::string, std::string> result;
    std::ifstream in(path);
    std::string line;
    bool in_group = false;
    while (std::getline(in, line))
    {
        line = trim(line);
        if (line.empty() || (line[0] == '#'))
        {
            continue;
        }

        if (line[0] == '[')
        {
            in_group = (line == "[Desktop Entry]");
            continue;
        }

        if (!in_group)
        {
            continue;
        }

        auto eq = line.find('=');
        if (eq == std::string::npos)
        {
            continue;
        }

        auto key = trim(line.substr(0, eq));
        if (!result.count(key))
        {
            result[key] = trim(line.substr(eq + 1));
        }
    }

    return result;
}

struct desktop_index_t
{
    bool built = false;
    std::map<std::string, std::string> by_id; // lowercase desktop id (without .desktop) -> Icon
    std::map<std::string, std::string> by_wmclass; // lowercase StartupWMClass -> Icon
    std::map<std::string, std::string> by_exec; // lowercase basename of Exec -> Icon

    void build()
    {
        built = true;
        for (auto& dir : data_dirs())
        {
            std::error_code ec;
            fs::path apps = fs::path(dir) / "applications";
            if (!fs::is_directory(apps, ec))
            {
                continue;
            }

            for (auto it = fs::recursive_directory_iterator(apps, ec);
                 !ec && (it != fs::recursive_directory_iterator()); it.increment(ec))
            {
                if (!it->is_regular_file(ec) || (it->path().extension() != ".desktop"))
                {
                    continue;
                }

                auto entry = read_desktop_entry(it->path().string());
                auto icon  = entry["Icon"];
                if (icon.empty())
                {
                    continue;
                }

                /* Desktop file id: path relative to applications/, '/' -> '-' */
                auto rel = fs::relative(it->path(), apps, ec).string();
                std::replace(rel.begin(), rel.end(), '/', '-');
                rel = lower(rel.substr(0, rel.size() - 8));
                by_id.emplace(rel, icon);

                if (!entry["StartupWMClass"].empty())
                {
                    by_wmclass.emplace(lower(entry["StartupWMClass"]), icon);
                }

                auto exec = entry["Exec"];
                if (!exec.empty())
                {
                    auto first = exec.substr(0, exec.find(' '));
                    first = first.substr(first.find_last_of('/') + 1);
                    by_exec.emplace(lower(first), icon);
                }
            }
        }
    }

    std::optional<std::string> find(const std::string& app_id)
    {
        if (!built)
        {
            build();
        }

        auto id = lower(app_id);
        if (by_id.count(id))
        {
            return by_id[id];
        }

        if (by_wmclass.count(id))
        {
            return by_wmclass[id];
        }

        /* Reverse-DNS ids, e.g. org.gnome.Nautilus -> nautilus */
        auto last = id.substr(id.find_last_of('.') + 1);
        for (auto& [k, v] : by_id)
        {
            if (k.size() > id.size() && ends_with(k, "." + id))
            {
                return v;
            }
        }

        if (by_id.count(last))
        {
            return by_id[last];
        }

        if (by_exec.count(id))
        {
            return by_exec[id];
        }

        return {};
    }
};


/** Icon directories of one theme. Files are probed lazily with stat(). */
struct theme_index_t
{
    struct dir_t
    {
        std::string path;
        int size = 0; // 0 for scalable
    };

    std::vector<dir_t> dirs;
    std::vector<std::string> inherits;
};

int parse_dir_size(const std::string& dirname)
{
    // "48x48", "48x48@2", "48", "scalable"
    if (dirname == "scalable")
    {
        return 0;
    }

    int w = 0;
    size_t i = 0;
    while (i < dirname.size() && isdigit((unsigned char)dirname[i]))
    {
        w = w * 10 + (dirname[i] - '0');
        i++;
    }

    if (i == 0)
    {
        return -1;
    }

    auto at = dirname.find('@');
    if (at != std::string::npos)
    {
        w *= std::max(1, atoi(dirname.c_str() + at + 1));
    }

    return w;
}

theme_index_t build_theme_index(const std::string& theme)
{
    theme_index_t index;
    for (auto& dir : data_dirs())
    {
        std::error_code ec;
        fs::path root = fs::path(dir) / "icons" / theme;
        if (!fs::is_directory(root, ec))
        {
            continue;
        }

        if (index.inherits.empty() && fs::exists(root / "index.theme", ec))
        {
            std::ifstream in((root / "index.theme").string());
            std::string line;
            while (std::getline(in, line))
            {
                line = trim(line);
                if (line.rfind("Inherits=", 0) == 0)
                {
                    std::string list = line.substr(9);
                    size_t start = 0;
                    while (start <= list.size())
                    {
                        size_t end = list.find(',', start);
                        if (end == std::string::npos)
                        {
                            end = list.size();
                        }

                        auto name = trim(list.substr(start, end - start));
                        if (!name.empty())
                        {
                            index.inherits.push_back(name);
                        }

                        start = end + 1;
                    }

                    break;
                }
            }
        }

        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::follow_directory_symlink,
            ec); !ec && (it != fs::recursive_directory_iterator()); it.increment(ec))
        {
            if (!it->is_directory(ec))
            {
                continue;
            }

            if (it.depth() >= 1)
            {
                it.disable_recursion_pending();
            }

            // Typical layouts: <size>/<context> or <context>/<size>. Never descend
            // into the icon directories themselves, they can hold thousands of files.
            int size = -1;
            bool apps = false;
            for (auto& part : fs::relative(it->path(), root, ec))
            {
                int s = parse_dir_size(part.string());
                if (s >= 0)
                {
                    size = s;
                }

                apps |= (part == "apps") || (part == "applications");
            }

            if ((size >= 0) && apps)
            {
                index.dirs.push_back({it->path().string(), size});
            }
        }
    }

    /* Scalable first, then biggest rasters first. */
    std::stable_sort(index.dirs.begin(), index.dirs.end(), [] (auto& a, auto& b)
    {
        int ka = (a.size == 0) ? INT32_MAX : a.size;
        int kb = (b.size == 0) ? INT32_MAX : b.size;
        return ka > kb;
    });

    return index;
}

class svg_icon_t : public app_icon_t
{
    RsvgHandle *handle;

  public:
    svg_icon_t(RsvgHandle *h) : handle(h)
    {}

    ~svg_icon_t()
    {
        g_object_unref(handle);
    }

    void draw(cairo_t *cr, double x, double y, double size) const override
    {
        RsvgRectangle viewport{x, y, size, size};
        rsvg_handle_render_document(handle, cr, &viewport, nullptr);
    }
};

class raster_icon_t : public app_icon_t
{
    cairo_surface_t *surface;

  public:
    raster_icon_t(cairo_surface_t *s) : surface(s)
    {}

    ~raster_icon_t()
    {
        cairo_surface_destroy(surface);
    }

    void draw(cairo_t *cr, double x, double y, double size) const override
    {
        int w = cairo_image_surface_get_width(surface);
        int h = cairo_image_surface_get_height(surface);
        if ((w <= 0) || (h <= 0))
        {
            return;
        }

        double sc = size / std::max(w, h);
        cairo_save(cr);
        cairo_translate(cr, x + (size - w * sc) / 2, y + (size - h * sc) / 2);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, surface, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr),
            (std::abs(sc - 1.0) < 1e-6) ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_restore(cr);
    }
};

std::shared_ptr<app_icon_t> load_icon_file(const std::string& path)
{
    if (ends_with(lower(path), ".svg") || ends_with(lower(path), ".svgz"))
    {
        GError *err = nullptr;
        RsvgHandle *h = rsvg_handle_new_from_file(path.c_str(), &err);
        if (!h)
        {
            if (err)
            {
                g_error_free(err);
            }

            return nullptr;
        }

        return std::make_shared<svg_icon_t>(h);
    }

    if (ends_with(lower(path), ".png"))
    {
        auto s = cairo_image_surface_create_from_png(path.c_str());
        if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
        {
            cairo_surface_destroy(s);
            return nullptr;
        }

        return std::make_shared<raster_icon_t>(s);
    }

    return nullptr;
}

struct icon_cache_t
{
    desktop_index_t desktop;
    std::map<std::string, theme_index_t> themes;
    std::map<std::string, std::shared_ptr<app_icon_t>> by_app; // key: theme + '\n' + app_id

    theme_index_t& theme(const std::string& name)
    {
        auto it = themes.find(name);
        if (it == themes.end())
        {
            it = themes.emplace(name, build_theme_index(name)).first;
        }

        return it->second;
    }

    std::optional<std::string> find_in_theme(const std::string& theme_name, const std::string& icon,
        std::set<std::string>& visited)
    {
        if (visited.count(theme_name))
        {
            return {};
        }

        visited.insert(theme_name);
        auto& index = theme(theme_name);
        for (auto& dir : index.dirs)
        {
            for (auto ext : {".svg", ".png"})
            {
                std::error_code ec;
                auto p = dir.path + "/" + icon + ext;
                if (fs::exists(p, ec))
                {
                    return p;
                }
            }
        }

        for (auto& parent : index.inherits)
        {
            if (auto r = find_in_theme(parent, icon, visited))
            {
                return r;
            }
        }

        return {};
    }

    std::shared_ptr<app_icon_t> resolve_icon_name(const std::string& name, const std::vector<std::string>& theme_chain)
    {
        if (name.empty())
        {
            return nullptr;
        }

        if (name[0] == '/')
        {
            return load_icon_file(name);
        }

        std::set<std::string> visited;
        for (auto& t : theme_chain)
        {
            if (auto path = find_in_theme(t, name, visited))
            {
                if (auto icon = load_icon_file(*path))
                {
                    return icon;
                }
            }
        }

        for (auto& dir : data_dirs())
        {
            for (auto ext : {".svg", ".png"})
            {
                auto p = dir + "/pixmaps/" + name + ext;
                std::error_code ec;
                if (fs::exists(p, ec))
                {
                    if (auto icon = load_icon_file(p))
                    {
                        return icon;
                    }
                }
            }
        }

        return nullptr;
    }
};

icon_cache_t& cache()
{
    static icon_cache_t c;
    return c;
}

/* Lookups run on a background thread. index_mutex covers the desktop and theme indices
 * (held for a whole lookup); map_mutex only the finished results, so the main thread
 * never waits for a lookup in progress. */
std::mutex index_mutex;
std::mutex map_mutex;

std::string gtk_icon_theme()
{
    const char *home = getenv("HOME");
    const char *xdg_config = getenv("XDG_CONFIG_HOME");
    std::string base = (xdg_config && *xdg_config) ? xdg_config : (home ? std::string(home) + "/.config" : "");
    for (auto file : {"/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini"})
    {
        std::ifstream in(base + file);
        std::string line;
        while (std::getline(in, line))
        {
            auto eq = line.find('=');
            if ((eq != std::string::npos) && (trim(line.substr(0, eq)) == "gtk-icon-theme-name"))
            {
                auto v = trim(line.substr(eq + 1));
                if (!v.empty() && (v.front() == '"'))
                {
                    v = v.substr(1, v.size() - 2);
                }

                if (!v.empty())
                {
                    return v;
                }
            }
        }
    }

    return "";
}
}

std::shared_ptr<app_icon_t> cached_app_icon(const std::string& app_id, const std::string& theme, bool& known)
{
    std::lock_guard lock{map_mutex};
    auto& c = cache();
    auto it = c.by_app.find(theme + "\n" + app_id);
    known = (it != c.by_app.end());
    return known ? it->second : nullptr;
}

std::shared_ptr<app_icon_t> lookup_app_icon(const std::string& app_id, const std::string& theme)
{
    bool known;
    if (auto icon = cached_app_icon(app_id, theme, known); known)
    {
        return icon;
    }

    std::lock_guard index_lock{index_mutex};
    auto& c = cache();
    auto key = theme + "\n" + app_id;

    std::vector<std::string> chain;
    std::string configured = theme.empty() ? gtk_icon_theme() : theme;
    if (!configured.empty())
    {
        chain.push_back(configured);
    }

    chain.push_back("hicolor");
    chain.push_back("Adwaita");

    std::vector<std::string> names;
    if (auto icon = c.desktop.find(app_id))
    {
        names.push_back(*icon);
    }

    names.push_back(app_id);
    names.push_back(lower(app_id));
    auto last = lower(app_id).substr(lower(app_id).find_last_of('.') + 1);
    names.push_back(last);

    std::shared_ptr<app_icon_t> result;
    for (auto& n : names)
    {
        if ((result = c.resolve_icon_name(n, chain)))
        {
            break;
        }
    }

    {
        std::lock_guard lock{map_mutex};
        c.by_app[key] = result;
    }

    return result;
}

void clear_icon_cache()
{
    std::lock_guard index_lock{index_mutex};
    std::lock_guard lock{map_mutex};
    auto& c = cache();
    c.by_app.clear();
    c.themes.clear();
    c.desktop = {};
}

namespace
{
std::unique_ptr<wfde::background_jobs_t> icon_jobs;
}

void icon_jobs_start()
{
    if (!icon_jobs)
    {
        icon_jobs = std::make_unique<wfde::background_jobs_t>();
    }
}

void icon_jobs_stop()
{
    icon_jobs.reset();
}

void request_app_icon(const std::string& app_id, const std::string& theme, std::function<void()> done)
{
    if (!icon_jobs)
    {
        lookup_app_icon(app_id, theme);
        if (done)
        {
            done();
        }

        return;
    }

    icon_jobs->post([app_id, theme] { lookup_app_icon(app_id, theme); }, std::move(done));
}
}
