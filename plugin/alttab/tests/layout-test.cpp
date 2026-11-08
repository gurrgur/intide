#include "layout.hpp"

#include <cstdio>
#include <cstdlib>
#include <cmath>

using namespace alttab;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static bool inside(const wf::geometry_t& in, const wf::geometry_t& out)
{
    return in.x >= out.x && in.y >= out.y && in.x + in.width <= out.x + out.width &&
           in.y + in.height <= out.y + out.height;
}

static bool overlap(const wf::geometry_t& a, const wf::geometry_t& b)
{
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

static void check_sane(const layout_params_t& p, const layout_result_t& r, size_t n)
{
    CHECK(r.tiles.size() == n);
    CHECK(inside(r.panel, p.area));
    for (size_t i = 0; i < r.tiles.size(); i++)
    {
        CHECK(inside(r.tiles[i].tile, r.panel));
        CHECK(inside(r.tiles[i].preview, r.tiles[i].content));
        CHECK(inside(r.tiles[i].content, r.tiles[i].tile));
        for (size_t j = i + 1; j < r.tiles.size(); j++)
        {
            CHECK(!overlap(r.tiles[i].tile, r.tiles[j].tile));
        }
    }
}

int main()
{
    layout_params_t p;
    p.area = {0, 0, 1920, 1080};

    // Empty
    CHECK(compute_layout(p, {}).tiles.empty());

    // A few windows: one row, centered, full size.
    {
        auto r = compute_layout(p, {16.0 / 9, 4.0 / 3, 1.0});
        check_sane(p, r, 3);
        CHECK(r.rows == 1);
        CHECK(r.content_size == p.content_size);
        double cx = r.panel.x + r.panel.width / 2;
        CHECK(std::abs(cx - 960) <= 1);
    }

    // Extreme aspects get letterboxed.
    {
        auto r = compute_layout(p, {10.0, 0.1});
        check_sane(p, r, 2);
        CHECK(r.tiles[0].content.width == std::round(2.0 * p.content_size));
        CHECK(r.tiles[0].preview.height < r.tiles[0].content.height);
        CHECK(r.tiles[1].preview.width < r.tiles[1].content.width);
    }

    // Many windows wrap into rows and shrink to fit.
    {
        std::vector<double> many(40, 16.0 / 9);
        auto r = compute_layout(p, many);
        check_sane(p, r, 40);
        CHECK(r.rows > 1);
        CHECK(r.content_size < p.content_size);
        CHECK(r.panel.height <= p.area.height * p.max_height + 1);

        // Up/down navigation stays in neighbouring rows.
        int below = vertical_neighbour(r, 0, 1);
        CHECK(r.tiles[below].row == 1);
        CHECK(vertical_neighbour(r, 0, -1) == 0);
        CHECK(vertical_neighbour(r, below, -1) == 0);

        auto& t = r.tiles[5].tile;
        CHECK(tile_at(r, {t.x + 1, t.y + 1}) == 5);
        CHECK(tile_at(r, {0, 0}) == -1);
    }

    // Icons style: fixed size, title strip at the bottom.
    {
        layout_params_t q = p;
        q.style = style_t::ICONS;
        q.content_size = 96;
        auto r = compute_layout(q, {1.0, 2.0, 0.5});
        check_sane(q, r, 3);
        CHECK(r.tiles[0].tile.width == r.tiles[1].tile.width);
        CHECK(r.label.height == q.label_height);
        CHECK(inside(r.label, r.panel));
        CHECK(r.label.y >= r.tiles[0].tile.y + r.tiles[0].tile.height);
    }

    // Offset area (second monitor)
    {
        layout_params_t q = p;
        q.area = {1920, 100, 1280, 800};
        auto r = compute_layout(q, {1.5, 1.5});
        check_sane(q, r, 2);
    }

    if (failures)
    {
        std::printf("%d failures\n", failures);
        return 1;
    }

    std::printf("layout: all good\n");
    return 0;
}
