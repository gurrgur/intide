#include "deco-node.hpp"
#include "painter.hpp"
#include "style.hpp"
#include "icons.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <array>
#include <map>
#include <tuple>

#include <linux/input-event-codes.h>

#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/scene-input.hpp>
#include <wayfire/scene-operations.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/render.hpp>
#include <wayfire/util.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/txn/transaction-manager.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>
#include <wayfire/unstable/wlr-surface-node.hpp>
#include <wayfire/unstable/translation-node.hpp>

extern "C" {
#include <wlr/xcursor.h>
}

namespace windeco
{
using steady = std::chrono::steady_clock;

namespace
{
/* Whether drawing @box can change anything in @damage. Every add_texture/add_rect rebinds
 * the framebuffer and converts the whole damage region, even for draws outside it, so
 * windeco skips those draws itself. */
bool touches(const wf::regionf_t& damage, const wf::geometry_t& box)
{
    for (const auto& b : damage)
    {
        if ((b.x1 < box.x + box.width) && (b.x2 > box.x) && (b.y1 < box.y + box.height) && (b.y2 > box.y))
        {
            return true;
        }
    }

    return false;
}

constexpr uint32_t DOUBLE_CLICK_MS = 500; // Windows default
constexpr double DRAG_THRESHOLD    = 4; // SM_CXDRAG, logical pixels
constexpr double CORNER_ZONE = 16; // diagonal resize zone along the edges

/* Same rounding as wf::render_target_t::framebuffer_texture_dst_box_from_geometry_box(),
 * so that we know exactly which framebuffer pixels the client surface covers. */
int floor_fb(double v)
{
    return (int)std::floor(v + 1e-2);
}

int ceil_fb(double v)
{
    return (int)std::ceil(v - 1e-2);
}

void fb_span(double pos, double size, int& out_pos, int& out_size)
{
    const double fpos  = (float)pos;
    const double fsize = (float)size;
    out_pos = floor_fb(fpos);
    const double rounded = std::round(fsize);
    out_size = (std::abs(fsize - rounded) < 1e-6) ? (int)rounded : (ceil_fb(fpos + fsize) - out_pos);
}

wf::color_t premultiplied(const rgba_t& c)
{
    return {c.r * c.a, c.g * c.a, c.b * c.a, c.a};
}

std::shared_ptr<wf::texture_t> to_texture(cairo_surface_t *surface)
{
    wf::owned_texture_t tex{surface};
    cairo_surface_destroy(surface);
    auto t = tex.get_texture();
    if (t)
    {
        /* The textures are rendered at the exact physical size: never filter. */
        t->set_filter_mode(WLR_SCALE_FILTER_NEAREST);
    }

    return t;
}

struct hover_anim_t
{
    double progress = 0;
    bool target     = false;
    steady::time_point last = steady::now();

    void set(bool hovered)
    {
        if (hovered != target)
        {
            last   = steady::now();
            target = hovered;
        }
    }

    /** @return true if still animating */
    bool update(int in_ms, int out_ms)
    {
        auto now = steady::now();
        double dt = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        double goal = target ? 1.0 : 0.0;
        int duration = target ? in_ms : out_ms;
        if (duration <= 0)
        {
            progress = goal;
        } else if (progress < goal)
        {
            progress = std::min(goal, progress + dt / duration);
        } else if (progress > goal)
        {
            progress = std::max(goal, progress - dt / duration);
        }

        return progress != goal;
    }
};

enum hit_kind_t
{
    HIT_NONE,
    HIT_TITLE,
    HIT_ICON,
    HIT_BUTTON,
    HIT_RESIZE,
};

struct hit_t
{
    hit_kind_t kind = HIT_NONE;
    int button = -1;
    uint32_t edges = 0;
};

/** Mapping between the decoration layout and a particular render target. */
struct target_info_t
{
    double scale = 1;
    double gx = 0, gy = 0; // target geometry origin
    int cx = 0, cy = 0; // client origin in framebuffer pixels
    int sx = 0, sy = 0, sw = 0, sh = 0; // main surface in framebuffer pixels
    px_layout_t layout;

    /** Whether a pixel relative to the client lies on the main surface. */
    bool on_surface(int x, int y) const
    {
        x += cx - sx;
        y += cy - sy;
        return (x >= 0) && (y >= 0) && (x < sw) && (y < sh);
    }

    wf::geometry_t to_logical(const ibox_t& rel) const
    {
        return {
            (cx + rel.x) / scale + gx,
            (cy + rel.y) / scale + gy,
            rel.w / scale,
            rel.h / scale,
        };
    }
};
}

/* ------------------------------------------------------------------------- */

class back_node_t : public wf::scene::node_t, public wf::pointer_interaction_t,
    public wf::touch_interaction_t
{
  public:
    std::weak_ptr<wf::toplevel_view_interface_t> _view;

    /* Region of the client cut away by the front node, to be restored for nodes below. */
    wf::regionf_t cut_saved;

    /* Outline only (client-side decorated window): no title bar, no margins. */
    const bool outline;

    back_node_t(wayfire_toplevel_view view, bool outline) : node_t(false), outline(outline)
    {
        _view = std::dynamic_pointer_cast<wf::toplevel_view_interface_t>(view->shared_from_this());
    }

    wayfire_toplevel_view view() const
    {
        auto v = _view.lock();
        return v ? v.get() : nullptr;
    }

    std::string stringify() const override
    {
        return "windeco-back";
    }

    /* ---------------------------------------------------------------- state */

    bool fullscreen() const
    {
        auto v = view();
        return !v || v->toplevel()->current().fullscreen;
    }

    frame_state_t frame_state() const
    {
        frame_state_t st;
        auto v = view();
        if (!v)
        {
            return st;
        }

        uint32_t edges = v->toplevel()->current().tiled_edges;
        st.maximized = (edges == wf::TILED_EDGES_ALL);
        st.tiled     = (edges != 0);
        st.has_minimize = st.has_maximize = (v->parent == nullptr);
        st.outline = outline;

        auto min = v->toplevel()->get_min_size();
        auto max = v->toplevel()->get_max_size();
        st.maximize_enabled = !((max.width > 0) && (max.height > 0) &&
            (min.width == max.width) && (min.height == max.height));
        return st;
    }

    /**
     * Where the client area starts, in node coordinates (the main surface is at 0, 0).
     * With full decorations the client is the main surface. In outline mode it is the
     * window geometry, which the client may have placed elsewhere (CSD title bar
     * subsurfaces above, shadows around the window).
     */
    wf::pointf_t client_origin() const
    {
        auto v = view();
        if (!outline || !v)
        {
            return {0, 0};
        }

        auto root = dynamic_cast<wf::scene::translation_node_t*>(v->get_surface_root_node().get());
        if (!root)
        {
            return {0, 0};
        }

        auto g = v->get_geometry();
        auto o = root->get_offset();
        return {g.x - o.x, g.y - o.y};
    }

    wf::scene::wlr_surface_node_t *main_surface_node() const
    {
        auto v = view();
        if (!v)
        {
            return nullptr;
        }

        for (auto& ch : v->get_surface_root_node()->get_children())
        {
            if (auto sn = dynamic_cast<wf::scene::wlr_surface_node_t*>(ch.get()))
            {
                return sn;
            }
        }

        return nullptr;
    }

    double output_scale() const
    {
        auto v = view();
        if (v && v->get_output())
        {
            return v->get_output()->handle->scale;
        }

        return 1.0;
    }

    /** Client size in logical coordinates. */
    wf::dimensionsf_t client_size() const
    {
        auto v = view();
        if (!v)
        {
            return {0, 0};
        }

        auto g = v->get_geometry();
        auto m = v->toplevel()->current().margins;
        return {std::max(0.0, g.width - m.left - m.right), std::max(0.0, g.height - m.top - m.bottom)};
    }

    target_info_t info_for(const wf::render_target_t& target) const
    {
        target_info_t info;
        info.scale = target.scale;
        info.gx    = target.geometry.x;
        info.gy    = target.geometry.y;

        auto cs = client_size();
        auto co = client_origin();
        int cw, ch;
        fb_span((co.x - target.geometry.x) * target.scale, cs.width * target.scale, info.cx, cw);
        fb_span((co.y - target.geometry.y) * target.scale, cs.height * target.scale, info.cy, ch);
        if (auto sn = main_surface_node())
        {
            /* Where the surface is actually drawn. With workarounds/use_native_buffer_size this
             * comes from the buffer and differs from the logical bounding box at fractional
             * scales (e.g. 833 logical px -> 1041 px drawn, not 1041.25). */
            auto sb = sn->get_bounding_box();
            wf::dimensionsf_t drawn{0, 0};
            if (sn->to_texture(&drawn) && (drawn.width > 0) && (drawn.height > 0))
            {
                sb.width  = drawn.width;
                sb.height = drawn.height;
            }

            fb_span((sb.x - target.geometry.x) * target.scale, sb.width * target.scale, info.sx, info.sw);
            fb_span((sb.y - target.geometry.y) * target.scale, sb.height * target.scale, info.sy, info.sh);
            if (outline)
            {
                /* A client-side decorated client draws its frame inset from its surface edge by
                 * its window geometry. At fractional scales the frame's edges fall inside pixels;
                 * clients like Chrome draw them there exactly, anti-aliased. Measure the edges from
                 * where the surface is actually drawn (its origin pixel) and keep only fully covered
                 * pixels in the client box, so the outline lies on the partially covered pixel of
                 * each edge rather than next to it, at every width. */
                const double left   = (co.x - sb.x) * target.scale;
                const double top    = (co.y - sb.y) * target.scale;
                const double right  = left + cs.width * target.scale;
                const double bottom = top + cs.height * target.scale;
                info.cx = info.sx + ceil_fb(left);
                info.cy = info.sy + ceil_fb(top);
                cw = std::max(1, info.sx + floor_fb(right) - info.cx);
                ch = std::max(1, info.sy + floor_fb(bottom) - info.cy);
            }
        }

        /* The caption fills the space up to the top of the view geometry. */
        const auto fs = frame_state();
        const int bt  = fs.maximized ? 0 : current_style().border_px;
        const int top = floor_fb((float)((-top_margin() - target.geometry.y) * target.scale));
        info.layout = compute_layout(current_style(), info.scale, cw, ch, fs, info.cy - top - bt);
        return info;
    }

    double top_margin() const
    {
        auto v = view();
        return v ? v->toplevel()->current().margins.top : 0.0;
    }

    /** Layout used for input, at the scale of the view's output. */
    px_layout_t input_layout() const
    {
        double s = output_scale();
        auto cs  = client_size();
        const auto fs = frame_state();
        const int bt  = fs.maximized ? 0 : current_style().border_px;
        return compute_layout(current_style(), s, (int)std::lround(cs.width * s),
            (int)std::lround(cs.height * s), fs, (int)std::lround(top_margin() * s) - bt);
    }

    double shadow_reach() const
    {
        const auto& st = current_style();
        if (!st.shadows)
        {
            return 0;
        }

        double a = 3 * st.shadow_active.sigma + std::abs(st.shadow_active.offset_y);
        double b = 3 * st.shadow_inactive.sigma + std::abs(st.shadow_inactive.offset_y);
        return std::max(a, b) + 2;
    }

    wf::geometry_t get_bounding_box() override
    {
        auto v = view();
        if (!v || fullscreen())
        {
            return {0, 0, 0, 0};
        }

        auto g = v->get_geometry();
        auto m = v->toplevel()->current().margins;
        auto co = client_origin();
        wf::geometry_t frame{co.x - m.left, co.y - m.top, g.width, g.height};
        double reach = std::max(current_style().resize_border, shadow_reach()) + 1;
        if (frame_state().maximized)
        {
            reach = 0;
        }

        return {frame.x - reach, frame.y - reach, frame.width + 2 * reach, frame.height + 2 * reach};
    }

    /** The title bar area, in node coordinates. */
    wf::geometry_t titlebar_box() const
    {
        auto v = view();
        if (!v || fullscreen())
        {
            return {0, 0, 0, 0};
        }

        auto g = v->get_geometry();
        auto m = v->toplevel()->current().margins;
        return {-m.left - 1, -m.top - 1, g.width + 2, m.top + 2};
    }

    void damage_titlebar()
    {
        wf::scene::damage_node(shared_from_this(), titlebar_box());
    }

    void damage_all()
    {
        wf::scene::damage_node(shared_from_this(), last_bbox);
        last_bbox = get_bounding_box();
        wf::scene::damage_node(shared_from_this(), last_bbox);
    }

    wf::geometry_t last_bbox{0, 0, 0, 0};

    /* ------------------------------------------------------------- caches */

    struct titlebar_key_t
    {
        int w = -1, h = -1;
        double scale = 0;
        bool active  = false;
        std::string title;
        app_icon_t *icon = nullptr;
        uint64_t serial  = 0;
        int radius = 0;
        ibox_t text, iconbox;

        auto tie() const
        {
            return std::tie(w, h, scale, active, title, icon, serial, radius, text, iconbox);
        }

        bool operator ==(const titlebar_key_t& o) const
        {
            return tie() == o.tie();
        }
    };

    struct button_key_t
    {
        button_kind_t kind;
        int w = -1, h = -1;
        double scale = 0;
        bool active  = false, pressed = false, enabled = true;
        double hover = -1;
        uint64_t serial = 0;
        int radius = 0;
        int dx_right = 0; // distance to the frame's right edge (affects the corner clip)

        auto tie() const
        {
            return std::tie(kind, w, h, scale, active, pressed, enabled, hover, serial, radius, dx_right);
        }

        bool operator ==(const button_key_t& o) const
        {
            return tie() == o.tie();
        }
    };

    struct corner_key_t
    {
        double scale = 0;
        bool active  = false;
        uint64_t serial = 0;
        int radius = 0;
        int border = 0;

        auto tie() const
        {
            return std::tie(scale, active, serial, radius, border);
        }

        bool operator ==(const corner_key_t& o) const
        {
            return tie() == o.tie();
        }
    };

    /* Painted textures, per scale: thumbnails (taskbar previews, Task View) render the
     * window at another scale than the output, and a single cache entry was repainted
     * with cairo and Pango on every frame as the two alternated. */
    struct scaled_cache_t
    {
        titlebar_key_t titlebar_key;
        std::shared_ptr<wf::texture_t> titlebar_tex;

        struct button_cache_t
        {
            button_key_t key;
            std::shared_ptr<wf::texture_t> tex;
        };

        std::vector<button_cache_t> button_cache;

        corner_key_t corner_key;
        std::shared_ptr<wf::texture_t> corner_tex[4]; // index: right + 2 * top
    };
    std::map<double, scaled_cache_t> scaled_caches;
    std::vector<hover_anim_t> hover_anims;

    scaled_cache_t& cache_for(double scale)
    {
        auto it = scaled_caches.find(scale);
        if (it == scaled_caches.end())
        {
            if (scaled_caches.size() >= 4)
            {
                scaled_caches.clear();
            }

            it = scaled_caches.emplace(scale, scaled_cache_t{}).first;
        }

        return it->second;
    }

    struct shadow_entry_t
    {
        std::unique_ptr<shadow_image_t> image;
        std::shared_ptr<wf::texture_t> tex;
    };

    /* key: scale, active, radius */
    std::map<std::tuple<double, bool, int>, shadow_entry_t> shadow_cache;
    uint64_t shadow_serial = 0;

    std::shared_ptr<app_icon_t> icon;
    bool icon_loaded = false;
    std::string icon_app_id;

    void drop_caches()
    {
        scaled_caches.clear();
        shadow_cache.clear();
        icon.reset();
        icon_loaded = false;
    }

    std::shared_ptr<app_icon_t> get_icon()
    {
        auto v = view();
        const auto& st = current_style();
        if (!v || !st.show_icon)
        {
            return nullptr;
        }

        if (!icon_loaded || (icon_app_id != v->get_app_id()))
        {
            icon_app_id = v->get_app_id();
            icon_loaded = true;
            bool known;
            icon = cached_app_icon(icon_app_id, st.icon_theme, known);
            if (!known)
            {
                /* Loading reads desktop entries, icon themes and SVGs: off the main thread.
                 * The title bar is drawn without the icon until it arrives. */
                std::weak_ptr<wf::scene::node_t> weak = shared_from_this();
                request_app_icon(icon_app_id, st.icon_theme, [weak] ()
                {
                    if (auto self = std::static_pointer_cast<back_node_t>(weak.lock()))
                    {
                        self->icon_loaded = false;
                        self->damage_titlebar();
                    }
                });
            }
        }

        return icon;
    }

    /* -------------------------------------------------- rounded corners */

    /* Corner pixels of the client for a canonical layout, keyed by (radius, border, outline).
     * Stored per corner (index: right + 2 * top), relative to that corner of the client.
     * Thumbnails (Task View, taskbar previews) render the same window at other scales,
     * so a few layouts are kept instead of recomputing them every frame. */
    using corner_key_t3 = std::tuple<int, int, bool>;
    std::map<corner_key_t3, std::array<std::vector<corner_pixel_t>, 4>> corner_canon;
    using corner_result_key_t = std::tuple<int, int, bool, int, int>;
    std::map<corner_result_key_t, std::vector<corner_pixel_t>> corner_results;

    const std::vector<corner_pixel_t>& corner_pixels(const px_layout_t& L)
    {
        const int border = std::max(L.bl, L.bb);
        corner_result_key_t rkey{L.radius, border, L.outline, L.cw, L.ch};
        if (auto it = corner_results.find(rkey); it != corner_results.end())
        {
            return it->second;
        }

        corner_key_t3 key{L.radius, border, L.outline};
        auto cit = corner_canon.find(key);
        if (cit == corner_canon.end())
        {
            if (corner_canon.size() > 8)
            {
                corner_canon.clear();
            }

            std::array<std::vector<corner_pixel_t>, 4> quads;
            px_layout_t canon = L;
            canon.cw = canon.ch = 2 * L.radius + 2;
            canon.frame = {-L.bl, -(L.caption + L.bt), canon.cw + L.bl + L.br,
                canon.ch + L.caption + L.bt + L.bb};
            for (auto p : client_corner_pixels(canon))
            {
                const bool right = p.x >= canon.cw / 2;
                const bool top   = p.y < canon.ch / 2;
                quads[right + 2 * top].push_back(
                    {right ? p.x - canon.cw : p.x, top ? p.y : p.y - canon.ch, p.coverage});
            }

            cit = corner_canon.emplace(key, std::move(quads)).first;
        }

        std::vector<corner_pixel_t> result;
        for (int q = 0; q < 4; q++)
        {
            const bool right = q & 1, top = q & 2;
            for (auto p : cit->second[q])
            {
                const int x = right ? p.x + L.cw : p.x;
                const int y = top ? p.y : p.y + L.ch;
                const bool x_ok = right ? (x >= L.cw / 2) : (x < L.cw / 2);
                const bool y_ok = top ? (y < L.ch / 2) : (y >= (L.outline ? L.ch / 2 : 0));
                if (x_ok && y_ok)
                {
                    result.push_back({x, y, p.coverage});
                }
            }
        }

        if (corner_results.size() > 16)
        {
            corner_results.clear();
        }

        return corner_results.emplace(rkey, std::move(result)).first->second;
    }

    /** The texture of the main client surface, if it can be sampled 1:1 per client pixel. */
    std::shared_ptr<wf::texture_t> client_texture() const
    {
        if (auto sn = main_surface_node())
        {
            auto tex = sn->to_texture();
            if (tex && (tex->get_transform() == WL_OUTPUT_TRANSFORM_NORMAL))
            {
                return tex;
            }
        }

        return nullptr;
    }

    /* ------------------------------------------------------------ render */

    wf::wl_idle_call idle_damage;

    void render_shadow(const wf::scene::render_instruction_t& data, const target_info_t& info,
        bool active)
    {
        const auto& st = current_style();
        const auto& L  = info.layout;
        if (shadow_serial != st.serial)
        {
            shadow_cache.clear();
            shadow_serial = st.serial;
        }

        auto key = std::make_tuple(info.scale, active, L.radius);
        auto it  = shadow_cache.find(key);
        if (it == shadow_cache.end())
        {
            if (shadow_cache.size() > 8)
            {
                shadow_cache.clear();
            }

            shadow_entry_t entry;
            entry.image = build_shadow(active ? st.shadow_active : st.shadow_inactive, info.scale, L.radius);
            /* Keep the surface alive in the image, upload a copy. */
            cairo_surface_reference(entry.image->surface);
            entry.tex = to_texture(entry.image->surface);
            it = shadow_cache.emplace(key, std::move(entry)).first;
        }

        auto& img = *it->second.image;
        auto tex  = it->second.tex;
        if (!tex)
        {
            return;
        }

        const int E = img.extent, K = img.core;
        const auto& f = L.frame;
        if ((f.w < 2 * K) || (f.h < 2 * K))
        {
            return;
        }

        /* 9-slice: source spans in the shadow image and destination spans around the frame. */
        struct span_t
        {
            int src, src_len, dst, dst_len;
        };

        span_t xs[3] = {
            {0, E + K, f.x - E, E + K},
            {E + K, 1, f.x + K, f.w - 2 * K},
            {E + K + 1, E + K, f.right() - K, E + K},
        };
        span_t ys[3] = {
            {0, E + K, f.y - E, E + K},
            {E + K, 1, f.y + K, f.h - 2 * K},
            {E + K + 1, E + K, f.bottom() - K, E + K},
        };

        for (int j = 0; j < 3; j++)
        {
            for (int i = 0; i < 3; i++)
            {
                if ((i == 1) && (j == 1))
                {
                    continue; // fully inside the frame: nothing to draw
                }

                if ((xs[i].dst_len <= 0) || (ys[j].dst_len <= 0))
                {
                    continue;
                }

                ibox_t dst{xs[i].dst, ys[j].dst, xs[i].dst_len, ys[j].dst_len};
                const auto box = info.to_logical(dst);
                if (!touches(data.damage, box))
                {
                    continue;
                }

                tex->set_source_box(wlr_fbox{(double)xs[i].src, (double)ys[j].src,
                    (double)xs[i].src_len, (double)ys[j].src_len});
                data.pass->add_texture(tex, data.target, box, data.damage);
            }
        }

        tex->set_source_box({});
    }

    /** Outline mode: the straight parts of the 1px ring around the client.
     * The rounded corners are drawn by the front node. */
    void render_outline(const wf::scene::render_instruction_t& data, const target_info_t& info, bool active)
    {
        const auto& st = current_style();
        const auto& L  = info.layout;
        const auto& f  = L.frame;
        const int R    = L.radius;
        const rgba_t border = active ? st.border_active : st.border_inactive;
        const ibox_t borders[4] = {
            {f.x, f.y + R, L.bl, f.h - 2 * R},
            {f.right() - L.br, f.y + R, L.br, f.h - 2 * R},
            {f.x + std::max(R, L.bl), f.y, f.w - 2 * std::max(R, L.bl), L.bt},
            {f.x + std::max(R, L.bl), L.ch, f.w - 2 * std::max(R, L.bl), L.bb},
        };
        for (auto& b : borders)
        {
            if (!b.empty() && touches(data.damage, info.to_logical(b)))
            {
                data.pass->add_rect(premultiplied(border), data.target, info.to_logical(b), data.damage);
            }
        }
    }

    void render(const wf::scene::render_instruction_t& data)
    {
        auto v = view();
        if (!v || fullscreen())
        {
            return;
        }

        const auto& st  = current_style();
        const auto info = info_for(data.target);
        const auto& L   = info.layout;
        const bool active = v->activated;
        const auto fs     = frame_state();
        if (st.shadows && !fs.maximized && (!outline || st.outline_shadows))
        {
            render_shadow(data, info, active);
        }

        if (outline)
        {
            render_outline(data, info, active);
            return;
        }

        /* Title bar (top border, caption background, icon and title) */
        titlebar_key_t tk;
        tk.w = L.titlebar.w;
        tk.h = L.titlebar.h;
        tk.scale  = info.scale;
        tk.active = active;
        tk.title  = v->get_title();
        auto ic = get_icon();
        tk.icon    = ic.get();
        tk.serial  = st.serial;
        tk.radius  = L.radius;
        tk.text    = L.text;
        tk.iconbox = L.icon;
        auto& C = cache_for(info.scale);
        if (!(tk == C.titlebar_key) || !C.titlebar_tex)
        {
            C.titlebar_tex = to_texture(paint_titlebar(st, L, active, tk.title, ic));
            C.titlebar_key = tk;
        }

        if (C.titlebar_tex && touches(data.damage, info.to_logical(L.titlebar)))
        {
            data.pass->add_texture(C.titlebar_tex, data.target, info.to_logical(L.titlebar), data.damage);
        }

        /* Side and bottom borders. Rounded bottom corners are drawn by the front node. */
        const rgba_t border = active ? st.border_active : st.border_inactive;
        const auto& f = L.frame;
        const int R   = L.radius;
        const ibox_t borders[3] = {
            {f.x, 0, L.bl, L.ch + L.bb - R},
            {f.right() - L.br, 0, L.br, L.ch + L.bb - R},
            {f.x + std::max(R, L.bl), L.ch, f.w - 2 * std::max(R, L.bl), L.bb},
        };
        for (auto& b : borders)
        {
            if (!b.empty() && touches(data.damage, info.to_logical(b)))
            {
                data.pass->add_rect(premultiplied(border), data.target, info.to_logical(b), data.damage);
            }
        }

        /* Caption buttons */
        if (C.button_cache.size() != L.buttons.size())
        {
            C.button_cache.assign(L.buttons.size(), {});
        }

        if (hover_anims.size() != L.buttons.size())
        {
            hover_anims.assign(L.buttons.size(), {});
        }

        bool animating = false;
        for (size_t i = 0; i < L.buttons.size(); i++)
        {
            animating |= hover_anims[i].update(st.fade_in_ms, st.fade_out_ms);
        }

        for (size_t i = 0; i < L.buttons.size(); i++)
        {
            const auto& btn = L.buttons[i];
            button_key_t bk;
            bk.kind    = btn.kind;
            bk.w       = btn.box.w;
            bk.h       = btn.box.h;
            bk.scale   = info.scale;
            bk.active  = active;
            bk.pressed = (pressed_button == (int)i) && (hovered_button == (int)i);
            bk.enabled = btn.enabled;
            bk.hover   = hover_anims[i].progress;
            bk.serial  = st.serial;
            bk.radius  = R;
            bk.dx_right = f.right() - btn.box.right();
            auto& cache = C.button_cache[i];
            if (!(cache.key == bk) || !cache.tex)
            {
                cache.tex = to_texture(paint_button(st, L, i, active, bk.hover, bk.pressed));
                cache.key = bk;
            }

            if (cache.tex && touches(data.damage, info.to_logical(btn.box)))
            {
                data.pass->add_texture(cache.tex, data.target, info.to_logical(btn.box), data.damage);
            }
        }

        if (animating)
        {
            idle_damage.run_once([this] ()
            {
                damage_titlebar();
            });
        }
    }

    /** Drawn above the client: the rounded bottom corners of the outline. */
    void render_front(const wf::scene::render_instruction_t& data)
    {
        auto v = view();
        if (!v || fullscreen())
        {
            return;
        }

        const auto& st  = current_style();
        const auto info = info_for(data.target);
        const auto& L   = info.layout;
        if (L.radius <= 0)
        {
            return;
        }

        /* Anti-aliasing of the client's rounded corners: the pixels on the edge were
         * cut away (the scene below shows through), now blend the client back in
         * with the exact coverage of each pixel. */
        if (auto tex = client_texture())
        {
            tex->set_filter_mode(WLR_SCALE_FILTER_NEAREST);
            auto src = tex->get_source_box().value_or(wlr_fbox{0, 0, 0, 0});
            if ((src.width <= 0) || (src.height <= 0))
            {
                src = {0, 0, (double)tex->get_width(), (double)tex->get_height()};
            }

            const double sx = src.width / std::max(1, info.sw);
            const double sy = src.height / std::max(1, info.sh);

            /* One draw per coverage level (1/32 steps) instead of one per pixel: the draw
             * covers the level's pixels' bounding box, clipped to exactly those pixels. */
            constexpr int LEVELS = 32;
            struct level_t
            {
                int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
                wf::regionf_t clip;
            };
            std::array<level_t, LEVELS + 1> levels;
            for (auto& p : corner_pixels(L))
            {
                if ((p.coverage <= 0.0f) || !info.on_surface(p.x, p.y))
                {
                    continue;
                }

                const auto box = info.to_logical({p.x, p.y, 1, 1});
                if (!touches(data.damage, box))
                {
                    continue;
                }

                auto& lv = levels[std::clamp((int)std::lround(p.coverage * LEVELS), 1, LEVELS)];
                lv.x0 = std::min(lv.x0, p.x);
                lv.y0 = std::min(lv.y0, p.y);
                lv.x1 = std::max(lv.x1, p.x + 1);
                lv.y1 = std::max(lv.y1, p.y + 1);
                lv.clip |= box;
            }

            for (int q = 1; q <= LEVELS; q++)
            {
                auto& lv = levels[q];
                if (lv.clip.empty())
                {
                    continue;
                }

                const int qx = lv.x0 + info.cx - info.sx, qy = lv.y0 + info.cy - info.sy;
                tex->set_source_box(wlr_fbox{src.x + qx * sx, src.y + qy * sy,
                    (lv.x1 - lv.x0) * sx, (lv.y1 - lv.y0) * sy});
                data.pass->add_texture(tex, data.target,
                    info.to_logical({lv.x0, lv.y0, lv.x1 - lv.x0, lv.y1 - lv.y0}),
                    lv.clip & data.damage, (float)q / LEVELS);
            }

            tex->set_source_box(src);
        }

        const bool active = v->activated;
        corner_key_t ck{info.scale, active, st.serial, L.radius, std::max(L.bl, L.bb)};
        const int corners = L.outline ? 4 : 2;
        auto& C = cache_for(info.scale);
        if (!(ck == C.corner_key) || !C.corner_tex[0] || !C.corner_tex[1] || ((corners == 4) && !C.corner_tex[3]))
        {
            for (int i = 0; i < corners; i++)
            {
                C.corner_tex[i] = to_texture(paint_corner(st, L, i & 1, i & 2, active));
            }

            C.corner_key = ck;
        }

        for (int i = 0; i < corners; i++)
        {
            if (C.corner_tex[i] && touches(data.damage, info.to_logical(corner_box(L, i & 1, i & 2))))
            {
                data.pass->add_texture(C.corner_tex[i], data.target,
                    info.to_logical(corner_box(L, i & 1, i & 2)), data.damage);
            }
        }
    }

    class render_instance_t : public wf::scene::render_instance_t
    {
        std::shared_ptr<back_node_t> self;
        wf::scene::damage_callback push_damage;
        wf::signal::connection_t<wf::scene::node_damage_signal> on_damage =
            [=] (wf::scene::node_damage_signal *ev)
        {
            push_damage(ev->region);
        };

      public:
        render_instance_t(back_node_t *self, wf::scene::damage_callback push_damage)
        {
            this->self = std::dynamic_pointer_cast<back_node_t>(self->shared_from_this());
            this->push_damage = push_damage;
            self->connect(&on_damage);
        }

        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& damage) override
        {
            /* Give the cut-away client corners back to the nodes below us. */
            if (!self->cut_saved.empty())
            {
                damage |= self->cut_saved;
                self->cut_saved.clear();
            }

            wf::regionf_t our_damage = damage & self->get_bounding_box();
            if (!our_damage.empty())
            {
                instructions.push_back(wf::scene::render_instruction_t{
                            .instance = this,
                            .target   = target,
                            .damage   = std::move(our_damage),
                        });
            }
        }

        void render(const wf::scene::render_instruction_t& data) override
        {
            self->render(data);
        }
    };

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *output = nullptr) override
    {
        instances.push_back(std::make_unique<render_instance_t>(this, push_damage));
    }

    /* ------------------------------------------------------------- input */

    int hovered_button = -1;
    int pressed_button = -1;
    bool title_grab    = false;
    wf::pointf_t grab_origin{0, 0};
    wf::pointf_t last_pos{0, 0};
    hit_kind_t last_click_kind = HIT_NONE;
    uint32_t last_click_edges  = 0;
    uint32_t last_click_time   = 0;
    wf::pointf_t last_click_pos{0, 0};

    hit_t hit_test(wf::pointf_t logical) const
    {
        hit_t hit;
        if (fullscreen())
        {
            return hit;
        }

        const auto& st = current_style();
        const auto L   = input_layout();
        const double s = L.scale;
        const auto co  = client_origin();
        const double x = (logical.x - co.x) * s, y = (logical.y - co.y) * s;
        const auto& f  = L.frame;
        const bool resizable = !frame_state().maximized;

        if ((x >= 0) && (x < L.cw) && (y >= 0) && (y < L.ch))
        {
            return hit; // client area
        }

        for (size_t i = 0; i < L.buttons.size(); i++)
        {
            if (L.buttons[i].box.contains(x, y))
            {
                hit.kind   = HIT_BUTTON;
                hit.button = i;
                return hit;
            }
        }

        const int corner = (int)std::lround(CORNER_ZONE * s);
        if (L.outline)
        {
            return hit_test_outline(L, x, y, corner);
        }

        if (L.titlebar.contains(x, y))
        {
            if (resizable && (y < f.y + L.bt + std::lround(st.top_resize_inside * s)))
            {
                hit.kind  = HIT_RESIZE;
                hit.edges = WLR_EDGE_TOP;
                if (x < f.x + corner)
                {
                    hit.edges |= WLR_EDGE_LEFT;
                } else if (x >= f.right() - corner)
                {
                    hit.edges |= WLR_EDGE_RIGHT;
                }

                return hit;
            }

            if (resizable && ((x < f.x + L.bl) || (x >= f.right() - L.br)))
            {
                hit.kind  = HIT_RESIZE;
                hit.edges = (x < f.x + L.bl) ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT;
                if (y < f.y + corner)
                {
                    hit.edges |= WLR_EDGE_TOP;
                }

                return hit;
            }

            hit.kind = L.icon.contains(x, y) ? HIT_ICON : HIT_TITLE;
            return hit;
        }

        if (!resizable)
        {
            return hit;
        }

        /* Left, right and bottom: border plus the invisible band outside. */
        const int band = (int)std::lround(st.resize_border * s);
        ibox_t outer{f.x - band, f.y, f.w + 2 * band, f.h + band};
        if (!outer.contains(x, y))
        {
            return hit;
        }

        uint32_t edges = 0;
        if (x < f.x + L.bl)
        {
            edges |= WLR_EDGE_LEFT;
        } else if (x >= f.right() - L.br)
        {
            edges |= WLR_EDGE_RIGHT;
        }

        if (y >= f.bottom() - L.bb)
        {
            edges |= WLR_EDGE_BOTTOM;
        }

        if (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT))
        {
            if (y >= f.bottom() - corner)
            {
                edges |= WLR_EDGE_BOTTOM;
            }
        }

        if (edges & WLR_EDGE_BOTTOM)
        {
            if (x < f.x + corner)
            {
                edges |= WLR_EDGE_LEFT;
            } else if (x >= f.right() - corner)
            {
                edges |= WLR_EDGE_RIGHT;
            }
        }

        if (edges)
        {
            hit.kind  = HIT_RESIZE;
            hit.edges = edges;
        }

        return hit;
    }

    /** Outline mode: only resizing, from the ring and the invisible band around it. */
    hit_t hit_test_outline(const px_layout_t& L, double x, double y, int corner) const
    {
        hit_t hit;
        if (frame_state().maximized)
        {
            return hit;
        }

        const auto& f  = L.frame;
        const int band = (int)std::lround(current_style().resize_border * L.scale);
        ibox_t outer{f.x - band, f.y - band, f.w + 2 * band, f.h + 2 * band};
        if (!outer.contains(x, y))
        {
            return hit;
        }

        uint32_t edges = 0;
        if (x < f.x + L.bl)
        {
            edges |= WLR_EDGE_LEFT;
        } else if (x >= f.right() - L.br)
        {
            edges |= WLR_EDGE_RIGHT;
        }

        if (y < f.y + L.bt)
        {
            edges |= WLR_EDGE_TOP;
        } else if (y >= f.bottom() - L.bb)
        {
            edges |= WLR_EDGE_BOTTOM;
        }

        /* Diagonal zones along the edges near the corners. */
        if (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT))
        {
            if (y < f.y + corner)
            {
                edges |= WLR_EDGE_TOP;
            } else if (y >= f.bottom() - corner)
            {
                edges |= WLR_EDGE_BOTTOM;
            }
        }

        if (edges & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM))
        {
            if (x < f.x + corner)
            {
                edges |= WLR_EDGE_LEFT;
            } else if (x >= f.right() - corner)
            {
                edges |= WLR_EDGE_RIGHT;
            }
        }

        if (edges)
        {
            hit.kind  = HIT_RESIZE;
            hit.edges = edges;
        }

        return hit;
    }

    std::optional<wf::scene::input_node_t> find_node_at(const wf::pointf_t& at) override
    {
        auto v = view();
        if (!v || !v->is_mapped())
        {
            return {};
        }

        if (hit_test(at).kind != HIT_NONE)
        {
            return wf::scene::input_node_t{
                .node = this,
                .local_coords = at,
            };
        }

        return {};
    }

    wf::pointer_interaction_t& pointer_interaction() override
    {
        return *this;
    }

    wf::touch_interaction_t& touch_interaction() override
    {
        return *this;
    }

    void set_hovered(int button)
    {
        /* While a button is held, only that button reacts. */
        int visual = button;
        if ((pressed_button >= 0) && (button != pressed_button))
        {
            visual = -1;
        }

        if (visual != hovered_button)
        {
            hovered_button = visual;
            for (size_t i = 0; i < hover_anims.size(); i++)
            {
                hover_anims[i].set((int)i == hovered_button);
            }

            damage_titlebar();
        }
    }

    void update_cursor(const hit_t& hit)
    {
        if (hit.kind == HIT_RESIZE)
        {
            wf::get_core().set_cursor(wlr_xcursor_get_resize_name((wlr_edges)hit.edges));
        } else
        {
            wf::get_core().set_cursor("default");
        }
    }

    void handle_pointer_enter(wf::pointf_t point) override
    {
        handle_pointer_motion(point, 0);
    }

    void handle_pointer_leave() override
    {
        title_grab     = false;
        pressed_button = -1;
        set_hovered(-1);
        damage_titlebar();
    }

    void handle_pointer_motion(wf::pointf_t to, uint32_t) override
    {
        last_pos = to;
        if (title_grab)
        {
            if (std::hypot(to.x - grab_origin.x, to.y - grab_origin.y) >= DRAG_THRESHOLD)
            {
                title_grab = false;
                if (auto v = view())
                {
                    wf::get_core().default_wm->move_request(v);
                }

                return;
            }
        }

        auto hit = hit_test(to);
        set_hovered(hit.kind == HIT_BUTTON ? hit.button : -1);
        update_cursor(hit);
    }

    bool is_double_click(hit_kind_t kind, uint32_t edges, uint32_t time, wf::pointf_t pos)
    {
        bool dbl = (last_click_kind == kind) && (last_click_edges == edges) &&
            (time - last_click_time <= DOUBLE_CLICK_MS) &&
            (std::abs(pos.x - last_click_pos.x) <= DRAG_THRESHOLD) &&
            (std::abs(pos.y - last_click_pos.y) <= DRAG_THRESHOLD);
        if (dbl)
        {
            last_click_kind = HIT_NONE;
        } else
        {
            last_click_kind  = kind;
            last_click_edges = edges;
            last_click_time  = time;
            last_click_pos   = pos;
        }

        return dbl;
    }

    void toggle_maximize(uint32_t edges)
    {
        auto v = view();
        if (!v)
        {
            return;
        }

        uint32_t current = v->pending_tiled_edges();
        if ((current & edges) == edges)
        {
            wf::get_core().default_wm->tile_request(v, current & ~edges);
        } else
        {
            wf::get_core().default_wm->tile_request(v, current | edges);
        }
    }

    void activate_button(int index)
    {
        auto v = view();
        if (!v)
        {
            return;
        }

        auto L = input_layout();
        if ((index < 0) || (index >= (int)L.buttons.size()) || !L.buttons[index].enabled)
        {
            return;
        }

        switch (L.buttons[index].kind)
        {
          case BUTTON_CLOSE:
            v->close();
            break;

          case BUTTON_MAXIMIZE:
          case BUTTON_RESTORE:
            toggle_maximize(wf::TILED_EDGES_ALL);
            break;

          case BUTTON_MINIMIZE:
            wf::get_core().default_wm->minimize_request(v, true);
            break;
        }
    }

    void show_window_menu(wf::pointf_t pos)
    {
        auto v = view();
        if (!v || !v->get_output())
        {
            return;
        }

        wf::view_show_window_menu_signal d;
        d.view = v;
        d.relative_position = {(int)pos.x, (int)pos.y};
        v->get_output()->emit(&d);
        wf::get_core().emit(&d);
    }

    void handle_press(uint32_t button, bool pressed, uint32_t time)
    {
        auto v = view();
        if (!v)
        {
            return;
        }

        auto hit = hit_test(last_pos);
        if (button == BTN_LEFT)
        {
            if (pressed)
            {
                switch (hit.kind)
                {
                  case HIT_BUTTON:
                    pressed_button = hit.button;
                    hovered_button = -2; // force refresh
                    set_hovered(hit.button);
                    break;

                  case HIT_RESIZE:
                    if (((hit.edges == WLR_EDGE_TOP) || (hit.edges == WLR_EDGE_BOTTOM)) &&
                        is_double_click(HIT_RESIZE, hit.edges, time, last_pos))
                    {
                        toggle_maximize(WLR_EDGE_TOP | WLR_EDGE_BOTTOM);
                    } else
                    {
                        wf::get_core().default_wm->resize_request(v, hit.edges);
                    }

                    break;

                  case HIT_TITLE:
                    if (is_double_click(HIT_TITLE, 0, time, last_pos))
                    {
                        toggle_maximize(wf::TILED_EDGES_ALL);
                    } else
                    {
                        title_grab  = true;
                        grab_origin = last_pos;
                    }

                    break;

                  case HIT_ICON:
                    if (is_double_click(HIT_ICON, 0, time, last_pos))
                    {
                        v->close();
                    } else
                    {
                        title_grab  = true;
                        grab_origin = last_pos;
                    }

                    break;

                  case HIT_NONE:
                    break;
                }
            } else
            {
                title_grab = false;
                if (pressed_button >= 0)
                {
                    int was = pressed_button;
                    pressed_button = -1;
                    hovered_button = -2;
                    set_hovered((hit.kind == HIT_BUTTON) ? hit.button : -1);
                    if ((hit.kind == HIT_BUTTON) && (hit.button == was))
                    {
                        activate_button(was);
                    }
                }
            }
        } else if ((button == BTN_RIGHT) && pressed)
        {
            if ((hit.kind == HIT_TITLE) || (hit.kind == HIT_ICON))
            {
                show_window_menu(last_pos);
            }
        }
    }

    void handle_pointer_button(const wlr_pointer_button_event& ev) override
    {
        handle_press(ev.button, ev.state == WL_POINTER_BUTTON_STATE_PRESSED, ev.time_msec);
    }

    void handle_touch_down(uint32_t time_ms, int finger_id, wf::pointf_t position) override
    {
        if (finger_id != 0)
        {
            return;
        }

        last_pos = position;
        auto hit = hit_test(position);
        set_hovered(hit.kind == HIT_BUTTON ? hit.button : -1);
        handle_press(BTN_LEFT, true, time_ms);
    }

    void handle_touch_up(uint32_t time_ms, int finger_id, wf::pointf_t lift_off_position) override
    {
        if (finger_id != 0)
        {
            return;
        }

        handle_press(BTN_LEFT, false, time_ms);
        handle_pointer_leave();
    }

    void handle_touch_motion(uint32_t time_ms, int finger_id, wf::pointf_t position) override
    {
        if (finger_id != 0)
        {
            return;
        }

        handle_pointer_motion(position, time_ms);
    }
};

/* ------------------------------------------------------------------------- */

/**
 * Sits above the client surface. With rounded corners it removes the client
 * pixels outside the rounded frame from the damage (so they show what is below
 * the window) and draws the anti-aliased bottom outline arcs on top.
 */
class front_node_t : public wf::scene::node_t
{
  public:
    std::shared_ptr<back_node_t> back;

    front_node_t(std::shared_ptr<back_node_t> back) : node_t(false), back(back)
    {}

    std::string stringify() const override
    {
        return "windeco-front";
    }

    wf::geometry_t get_bounding_box() override
    {
        auto v = back->view();
        if (!v || back->fullscreen())
        {
            return {0, 0, 0, 0};
        }

        auto g = v->get_geometry();
        auto m = v->toplevel()->current().margins;
        if (back->outline)
        {
            /* The ring is outside the client: one physical pixel, at most one logical pixel. */
            auto co = back->client_origin();
            return {co.x - 1, co.y - 1, g.width + 2, g.height + 2};
        }

        return {-m.left, -m.top, g.width, g.height};
    }

    class render_instance_t : public wf::scene::render_instance_t
    {
        std::shared_ptr<front_node_t> self;
        wf::scene::damage_callback push_damage;
        /* Corner pixels to cut out of the client, relative to the target origin. */
        using cut_key_t = std::tuple<int, int, bool, int, int, int, int, int, int, int, int, double, bool>;
        cut_key_t cut_key{-1, -1, false, 0, 0, 0, 0, 0, 0, 0, 0, 0.0, false};
        wf::regionf_t cut_relative;
        wf::signal::connection_t<wf::scene::node_damage_signal> on_damage =
            [=] (wf::scene::node_damage_signal *ev)
        {
            push_damage(ev->region);
        };

      public:
        render_instance_t(front_node_t *self, wf::scene::damage_callback push_damage)
        {
            this->self = std::dynamic_pointer_cast<front_node_t>(self->shared_from_this());
            this->push_damage = push_damage;
            self->connect(&on_damage);
        }

        void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
            const wf::render_target_t& target, wf::regionf_t& damage) override
        {
            auto& back = *self->back;
            back.cut_saved.clear();
            if (back.fullscreen() || !back.view())
            {
                return;
            }

            const auto info = back.info_for(target);
            const auto& L   = info.layout;
            wf::regionf_t cut;
            if (L.outline)
            {
                /* Client-side decorated windows may draw outside of their window geometry:
                 * their own shadows, or a row of pixels at fractional scales because the
                 * geometry is in whole logical pixels. Hide all of it, so that the outline
                 * is exactly around the window. */
                wf::regionf_t outside{back.view()->get_surface_root_node()->get_children_bounding_box()};
                outside ^= info.to_logical({0, 0, L.cw, L.ch});
                cut |= outside;
            }

            if (L.radius <= 0)
            {
                if (!cut.empty())
                {
                    back.cut_saved = damage & cut;
                    damage ^= cut;
                }

                return;
            }

            wf::regionf_t corners;
            for (int i = 0; i < (L.outline ? 4 : 2); i++)
            {
                corners |= info.to_logical(corner_box(L, i & 1, i & 2));
            }
            wf::regionf_t our_damage = damage & corners;

            /* The corner pixels only matter where the corners are damaged. Their region is
             * built once per layout (relative to the target origin) and moved into place. */
            if (!our_damage.empty())
            {
                /* Without a client texture we cannot blend partial pixels: keep them. */
                const bool can_blend = (back.client_texture() != nullptr);
                cut_key_t key{L.radius, std::max(L.bl, L.bb), L.outline, L.cw, L.ch, info.cx, info.cy,
                    info.sx, info.sy, info.sw, info.sh, info.scale, can_blend};
                if (!(key == cut_key))
                {
                    auto origin = info;
                    origin.gx = origin.gy = 0;
                    cut_relative.clear();
                    for (auto& p : back.corner_pixels(L))
                    {
                        if ((can_blend && origin.on_surface(p.x, p.y)) || (p.coverage <= 0.0f))
                        {
                            cut_relative |= origin.to_logical({p.x, p.y, 1, 1});
                        }
                    }

                    cut_key = key;
                }

                cut |= cut_relative + wf::pointf_t{info.gx, info.gy};
            }

            if (!cut.empty())
            {
                back.cut_saved = damage & cut;
                damage ^= cut;
            }

            if (!our_damage.empty())
            {
                instructions.push_back(wf::scene::render_instruction_t{
                            .instance = this,
                            .target   = target,
                            .damage   = std::move(our_damage),
                        });
            }
        }

        void render(const wf::scene::render_instruction_t& data) override
        {
            self->back->render_front(data);
        }
    };

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *output = nullptr) override
    {
        instances.push_back(std::make_unique<render_instance_t>(this, push_damage));
    }
};

/* ------------------------------------------------------------------------- */

decorator_t::decorator_t(wayfire_toplevel_view view, bool outline) : view(view), outline(outline)
{
    back  = std::make_shared<back_node_t>(view, outline);
    front = std::make_shared<front_node_t>(back);
    wf::scene::add_back(view->get_surface_root_node(), back);
    wf::scene::add_front(view->get_surface_root_node(), front);
    back->last_bbox = back->get_bounding_box();

    on_activated = [this] (auto)
    {
        back->damage_all();
    };
    on_geometry_changed = [this] (auto)
    {
        back->damage_all();
    };
    on_fullscreen = [this] (auto)
    {
        back->damage_all();
    };
    on_tiled = [this] (auto)
    {
        back->damage_all();
    };
    on_title_changed = [this] (auto)
    {
        back->damage_titlebar();
    };
    on_app_id_changed = [this] (auto)
    {
        back->icon_loaded = false;
        back->damage_all();
    };
    on_set_output = [this] (auto)
    {
        /* The scale may have changed, and with it the margins. */
        wf::get_core().tx_manager->schedule_object(this->view->toplevel());
        back->damage_all();
    };

    view->connect(&on_activated);
    view->connect(&on_geometry_changed);
    view->connect(&on_fullscreen);
    view->connect(&on_tiled);
    view->connect(&on_title_changed);
    view->connect(&on_app_id_changed);
    view->connect(&on_set_output);
}

decorator_t::~decorator_t()
{
    back->damage_all();
    wf::scene::remove_child(front);
    wf::scene::remove_child(back);
}

wf::decoration_margins_t decorator_t::get_margins(const wf::toplevel_state_t& state)
{
    if (state.fullscreen)
    {
        return {0, 0, 0, 0};
    }

    frame_state_t fs;
    fs.maximized = (state.tiled_edges == wf::TILED_EDGES_ALL);
    fs.tiled     = (state.tiled_edges != 0);
    fs.outline   = outline;
    auto m = compute_margins(current_style(), back->output_scale(), fs);
    return wf::decoration_margins_t{
        .left   = m.left,
        .right  = m.right,
        .bottom = m.bottom,
        .top    = m.top,
    };
}

void decorator_t::style_changed()
{
    back->drop_caches();
    back->damage_all();
}
}
