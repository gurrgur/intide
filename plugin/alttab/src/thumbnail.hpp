#pragma once

#include <memory>
#include <deque>
#include <vector>

#include <wayfire/output.hpp>
#include <wayfire/render.hpp>
#include <wayfire/scene.hpp>
#include <wayfire/toplevel-view.hpp>

#include "rounded.hpp"

namespace alttab
{
/**
 * Live, downscaled copy of a window with rounded corners.
 *
 * The window is rendered at full resolution, halved with bilinear filtering
 * until it is at most twice the wanted size (so text doesn't alias), and then
 * drawn into the final buffer with anti-aliased rounded corners. Only redone
 * when the window was damaged or the wanted size changed.
 */
class thumbnail_t
{
  public:
    thumbnail_t(wayfire_toplevel_view view, wf::output_t *output);

    /** The window changed: render again on the next update(). */
    void damage()
    {
        dirty = true;
    }

    /**
     * Bring the thumbnail up to date and return it, or nullptr if the window
     * has nothing to show.
     *
     * @param instances Render instances of view->get_surface_root_node().
     * @param size      Logical size of the thumbnail on screen.
     * @param radius    Corner radius, logical pixels.
     */
    std::shared_ptr<wf::texture_t> update(std::vector<wf::scene::render_instance_uptr>& instances,
        wf::dimensions_t size, double radius);

    /** Whether update() would render (the window changed, or the size or radius did). */
    bool needs_update(wf::dimensions_t size, double radius) const;

    /** The last rendered thumbnail without updating it, or nullptr if there is none yet. */
    std::shared_ptr<wf::texture_t> current() const;

    /** The rectangle of the window that is shown (window geometry, output-local). */
    wf::geometry_t source_box() const;

  private:
    wayfire_toplevel_view view;
    wf::output_t *output;
    bool dirty = true;

    wf::auxilliary_buffer_t full;
    // A deque: appending a level must not move the previous one, which is the source of
    // the next blit (a vector reallocation left it dangling and crashed Wayfire).
    std::deque<wf::auxilliary_buffer_t> levels;
    wf::auxilliary_buffer_t final;
    bool have_final = false;

    wf::dimensions_t last_size{0, 0};
    double last_radius = -1;
    float last_scale   = 0;

    rounded_mask_t mask;
};
}
