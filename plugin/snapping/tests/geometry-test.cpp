#include "geometry.hpp"
#include <cassert>
#include <cmath>

struct rect { double x, y, width, height; };
using wfde::snapping::point;
using wfde::snapping::frame_anchor;
using wfde::snapping::render_anchor;
using wfde::snapping::edge_slot;

int main()
{
    auto near = [] (double a, double b) { assert(std::abs(a - b) < 1e-8); };
    // Original regression: maximized bounds lack restored SSD shadows (61 logical pixels).
    rect maximized{0, 0, 1280, 720};
    auto anchor = frame_anchor(maximized, point{426, 12});
    rect restored{291, 96, 698, 528}, shadows{230, 35, 820, 650};
    auto relative = render_anchor(restored, shadows, anchor);
    near(260 - relative.y * shadows.height + 61, 248);
    near(420 - relative.x * shadows.width + 61, 420 - 426.0 / 1280 * 698);
    // The stock whole-render-box fraction leaves the frame below the pointer.
    assert(260 - (12.0 / 720) * shadows.height + 61 > 260);
    // CSD has its own shadow extents, not SSD margins. Preserve same fixed titlebar offset.
    auto csd = render_anchor(rect{0, 0, 600, 400}, rect{-18, -12, 636, 436}, anchor);
    near(260 - csd.y * 436 + 12, 248);
    // Negative layout/workarea origins and fractional logical pixels do not change anchoring.
    auto negative = frame_anchor(rect{-1200.5, -600.25, 1024, 576}, point{-859.7, -588.25});
    near(negative.y, 12);
    auto scaled = render_anchor(rect{-1200.5, -600.25, 600, 400},
        rect{-1248.5, -648.25, 696, 496}, negative);
    near(-100 - scaled.y * 496 + 48, -112);
    // Offset workarea catches stock calc_slot's g.x-versus-g.y bottom-distance typo.
    rect work{-100, 40, 1001, 701};
    assert(edge_slot(work, point{400, 741}, 10, 50) == 2);
    assert(edge_slot(work, point{400, 500}, 10, 50) == 0);
    assert(edge_slot(work, point{-100, 390}, 10, 50) == 4);
    assert(edge_slot(work, point{901, 390}, 10, 50) == 6);
    assert(edge_slot(work, point{400, 40}, 10, 50) == 5);
    assert(edge_slot(work, point{-98, 42}, 10, 50) == 7);
    assert(edge_slot(work, point{899, 42}, 10, 50) == 9);
    assert(edge_slot(work, point{-98, 739}, 10, 50) == 1);
    assert(edge_slot(work, point{899, 739}, 10, 50) == 3);
    assert(edge_slot(work, point{-49, 51}, 10, 50) == 0);
}
