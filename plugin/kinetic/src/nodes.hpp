#pragma once

#include <memory>

#include <wayfire/geometry.hpp>
#include <wayfire/render.hpp>
#include <wayfire/scene-render.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/view-transform.hpp>
#include <wayfire/view.hpp>

namespace kinetic
{
/**
 * Shows a frozen copy of a view's contents. Used for close animations: once a
 * view is unmapped its surfaces may be gone, so the animation shows this
 * snapshot (taken just before unmap) instead.
 */
class snapshot_node_t : public wf::scene::node_t
{
  public:
    explicit snapshot_node_t(wayfire_view view);

    wf::geometry_t get_bounding_box() override
    {
        return bbox;
    }

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *shown_on) override;

    std::string stringify() const override
    {
        return "kinetic-snapshot " + stringify_flags();
    }

  private:
    class render_instance_t;
    wf::auxilliary_buffer_t buffer;
    wf::geometry_t bbox;
};

/**
 * Transformer for geometry changes (maximize, tile, fullscreen and back).
 *
 * The live view is scaled and moved so that its window geometry fills
 * @displayed. On top, the snapshot of the view's window geometry from before
 * the change is stretched to the same rectangle and faded out with
 * @overlay_alpha.
 */
class crossfade_node_t : public wf::scene::view_2d_transformer_t
{
  public:
    explicit crossfade_node_t(wayfire_toplevel_view view);

    /* Take a new "before" snapshot of the view as it looks right now. */
    void capture();

    wf::geometry_t displayed;
    double overlay_alpha = 1.0;

    float get_scale_x() const override;
    float get_scale_y() const override;
    float get_translation_x() const override;
    float get_translation_y() const override;

    void gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::scene::damage_callback push_damage, wf::output_t *shown_on) override;

    std::string stringify() const override
    {
        return "kinetic-crossfade";
    }

  private:
    class overlay_instance_t;
    wayfire_toplevel_view tview;
    wf::auxilliary_buffer_t buffer; /* window geometry only */
};
}
