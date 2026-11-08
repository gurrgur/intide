#pragma once

#include <optional>
#include <vector>

#include <wayfire/output.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/plugins/common/cairo-util.hpp>

namespace overview
{
/** One workspace drawn as a card. */
struct card_t
{
    wf::point_t ws;
    /* Where the whole workspace is drawn, output-local coordinates. */
    wf::geometry_t rect;
};

/** Everything the stage draws, set by the plugin before each frame. */
struct stage_params_t
{
    std::vector<card_t> cards;
    /* Corner radius of the cards, logical pixels. */
    double radius = 0;
    /* Color behind everything (visible between cards). */
    wf::color_t base_color{0.1, 0.1, 0.1, 1};
    /* Opacity of the wallpaper drawn over base_color. */
    double wallpaper_alpha = 0;
    /* Blur strength of the wallpaper: number of halvings, 0 = sharp. */
    int wallpaper_blur = 0;
    /* Black dimming over the wallpaper. */
    double dim = 0;

    /* Highlight frame around the hovered window, output-local. */
    std::optional<wf::geometry_t> frame;
    wf::color_t frame_color{0, 0, 0, 0};
    int frame_width = 0;
    double frame_radius = 0;
    /* Windows stacked above the highlighted one, output-local: the frame is not drawn there. */
    std::vector<wf::geometry_t> frame_occluders;

    /* Opacity of a copy of the panels (TOP layer) drawn on top, to fade them in and out. */
    double panels_alpha = 0;

    /* Title label, output-local. */
    std::shared_ptr<wf::texture_t> label;
    wf::geometry_t label_rect{0, 0, 0, 0};
};

/**
 * Renders the workspaces of one row as cards over the (dimmed) wallpaper.
 * Each card shows the background, bottom and workspace layers of its
 * workspace, so panels (top/overlay layers) stay on top as usual.
 *
 * Insert it at the front of the WORKSPACE layer: it covers all windows but
 * stays below panels.
 */
class stage_node_t : public wf::scene::node_t
{
  public:
    stage_node_t(wf::output_t *output);
    ~stage_node_t();

    stage_params_t params;

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *shown_on) override;
    wf::geometry_t get_bounding_box() override;
    std::string stringify() const override;

    /** Request a repaint of the whole stage. */
    void damage();

    /**
     * Draw @node (a view's root node, output-local coordinates) on top of the
     * cards instead of on its workspace card, e.g. a window being dragged.
     * nullptr puts it back.
     */
    void set_floating(wf::scene::node_ptr node);

    class impl;
    std::unique_ptr<impl> priv;
};
}
