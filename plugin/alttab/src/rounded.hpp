#pragma once

#include <memory>
#include <vector>

#include <wayfire/geometry.hpp>
#include <wayfire/output.hpp>
#include <wayfire/region.hpp>
#include <wayfire/render.hpp>
#include <wayfire/scene.hpp>

namespace alttab
{
/**
 * Anti-aliased rounded rectangle as regions of equal coverage, so it can be
 * drawn with plain render-pass operations on any renderer.
 */
class rounded_mask_t
{
  public:
    /** Rebuild if the shape changed. Size and radius are logical, @scale the output scale. */
    void update(wf::dimensions_t size, double radius, float scale);

    /** (coverage, region in logical units of the rectangle) */
    std::vector<std::pair<float, wf::regionf_t>> levels;

  private:
    wf::dimensions_t size{0, 0};
    double radius = -1;
    float scale   = 0;
};

wf::buffer_allocation_hints_t buffer_hints(wf::output_t *output, bool alpha = true);

/**
 * Draw @src (stretched) into @dst, which is (re)allocated for a logical
 * rectangle of @size at @scale, with the rounded corners of @mask.
 */
void copy_rounded(wf::auxilliary_buffer_t& dst, const std::shared_ptr<wf::texture_t>& src,
    wf::dimensions_t size, float scale, const rounded_mask_t& mask, wf::output_t *output);

/**
 * Halve @levels.size() - 1 times starting from levels[0] and scale back up:
 * a cheap blur of levels[0] (each step averages 2x2 pixels). levels[0] is
 * replaced by the result.
 */
void blur_by_halving(std::vector<wf::auxilliary_buffer_t>& levels, wf::dimensions_t size,
    wf::output_t *output);
}
