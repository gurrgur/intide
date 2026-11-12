#pragma once

#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <wayfire/output.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/toplevel-view.hpp>

#include "painter.hpp"
#include "thumbnail.hpp"

namespace alttab
{
struct tile_t
{
    wayfire_toplevel_view view;
    /* Output-local rectangles (before the open animation's zoom). */
    wf::geometry_t tile, header, content, preview;
    painted_t header_tex; /* thumbnails style */
    painted_t icon_tex;   /* icons style, and the fallback for empty thumbnails */
    bool dimmed = false;  /* minimized windows are shown faded */
};

/** Everything the panel draws, set by the plugin. All rectangles are output-local. */
struct panel_state_t
{
    bool thumbnails = true;
    /* Open animation: 0..1 fades and zooms the panel in. */
    double opacity = 1;
    double zoom    = 1;
    /* Darkening of the whole output behind the panel. */
    double dim = 0;

    wf::geometry_t panel{0, 0, 0, 0};
    double panel_radius = 0;
    painted_t panel_tex; /* covers panel grown by shadow on each side */
    /* Blur of what is behind the panel: number of halvings, 0 = off. */
    int blur = 0;
    double shadow = 0;

    std::vector<tile_t> tiles;
    double thumb_radius = 6;

    std::optional<wf::geometry_t> selection;
    painted_t selection_tex;

    std::optional<wf::geometry_t> close_button;
    painted_t close_tex;

    std::optional<wf::geometry_t> label;
    painted_t label_tex;
};

/**
 * Draws the switcher on one output: dim, panel, live thumbnails, headers,
 * selection. Lives at the front of the OVERLAY layer.
 */
class panel_node_t : public wf::scene::node_t
{
  public:
    panel_node_t(wf::output_t *output);

    panel_state_t state;

    /** Damage the whole area the panel (and dim) covers. */
    void damage_all();
    /** The set of windows changed: regenerate thumbnail render instances. */
    void tiles_changed();
    /** Take a new snapshot of what is behind the panel on the next frame. */
    void backdrop_changed()
    {
        backdrop_dirty = true;
    }

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *shown_on) override;
    wf::geometry_t get_bounding_box() override;
    std::string stringify() const override;

    wf::output_t *output;
    std::map<wayfire_toplevel_view, std::unique_ptr<thumbnail_t>> thumbs;

    /* Output-local -> global, applying the open zoom around the panel center. */
    wf::geometry_t to_screen(wf::geometry_t g) const;

    /* Blurred snapshot of what is behind the panel, with its rounded shape. */
    std::shared_ptr<wf::texture_t> backdrop();

    /** Whether the next backdrop() renders it (several render passes). */
    bool backdrop_pending() const
    {
        return backdrop_dirty;
    }

  private:
    bool backdrop_dirty = true;
    bool backdrop_valid = false;
    std::vector<wf::auxilliary_buffer_t> backdrop_levels;
    wf::auxilliary_buffer_t backdrop_final;
    rounded_mask_t backdrop_mask;
    void update_backdrop();
};
}
