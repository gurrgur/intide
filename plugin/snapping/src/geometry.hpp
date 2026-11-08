#pragma once

#include <algorithm>

namespace wfde::snapping
{
struct point
{
    double x, y;
};

// Frame coordinates exclude shadows; Y is a titlebar distance, not a height fraction.
template<class Box, class Point>
point frame_anchor(const Box& frame, const Point& press)
{
    return {std::clamp((press.x - frame.x) / frame.width, 0.0, 1.0),
        std::clamp(press.y - frame.y, 0.0, double(frame.height))};
}

template<class Box>
point render_anchor(const Box& frame, const Box& bounds, point anchor)
{
    return {(frame.x - bounds.x + anchor.x * frame.width) / bounds.width,
        (frame.y - bounds.y + std::min(anchor.y, double(frame.height))) / bounds.height};
}

// Output-local logical coordinates, including workarea offsets (not layout origins).
template<class Box, class Point>
int edge_slot(const Box& area, const Point& p, int edge, int corner)
{
    const double left = p.x - area.x, right = area.x + area.width - p.x;
    const double top = p.y - area.y, bottom = area.y + area.height - p.y;
    if ((left <= edge && top <= corner) || (left <= corner && top <= edge)) return 7;
    if ((right <= edge && top <= corner) || (right <= corner && top <= edge)) return 9;
    if ((right <= edge && bottom <= corner) || (right <= corner && bottom <= edge)) return 3;
    if ((left <= edge && bottom <= corner) || (left <= corner && bottom <= edge)) return 1;
    if (left <= edge) return 4;
    if (right <= edge) return 6;
    if (top <= edge) return 5;
    if (bottom <= edge) return 2;
    return 0;
}
}
