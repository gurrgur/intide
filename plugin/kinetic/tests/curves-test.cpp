#include "curves.hpp"

#include <cstdio>
#include <cstdlib>

using namespace kinetic;

static int failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
    } while (0)

static bool near(double a, double b, double eps = 1e-9)
{
    return std::abs(a - b) < eps;
}

int main()
{
    const char *names[] = {
        "linear", "in-sine", "out-sine", "in-out-sine", "in-quad", "out-quad", "in-out-quad",
        "in-cubic", "out-cubic", "in-out-cubic", "in-quart", "out-quart", "in-quint", "out-quint",
        "in-expo", "out-expo", "in-out-expo", "in-circ", "out-circ", "in-out-circ",
        "window-open", "window-close",
    };

    for (auto name : names)
    {
        curve_t c;
        CHECK(curve_t::parse(name, c));
        /* Endpoints are exact and the curve never goes backwards. */
        CHECK(near(c(0.0), 0.0));
        CHECK(near(c(1.0), 1.0));
        double prev = 0;
        for (int i = 1; i <= 1000; i++)
        {
            double v = c(i / 1000.0);
            CHECK(v >= prev - 1e-12);
            prev = v;
        }

        /* Clamped outside [0, 1]. */
        CHECK(near(c(-1.0), 0.0));
        CHECK(near(c(2.0), 1.0));
    }

    curve_t c;
    CHECK(!curve_t::parse("bogus", c));
    CHECK(!curve_t::parse("out-bogus", c));
    CHECK(c.kind == curve_t::EXPO && c.dir == curve_t::OUT);

    /* Out-expo covers ~30% in the first 60 Hz frame of a 317 ms animation. */
    curve_t::parse("out-expo", c);
    double first = c(1000.0 / 60.0 / 317.0);
    CHECK(first > 0.29 && first < 0.32);

    /* Labwc design: evaluate the CSS curve at x(t), not y(progress). */
    for (bool opening : {true, false})
    {
        curve_t css;
        CHECK(curve_t::parse(opening ? "window-open" : "window-close", css));
        for (int i = 1; i < 100; ++i)
        {
            double t = i / 100.0, s = 1 - t;
            double x = 3 * s * s * t * (opening ? .1 : 0) +
                3 * s * t * t * (opening ? .2 : .58) + t * t * t;
            double y = 3 * s * s * t * (opening ? .9 : 0) + 3 * s * t * t + t * t * t;
            CHECK(near(css(x), y, 1e-8));
        }
    }
    curve_t fade;
    CHECK(curve_t::parse("out-circ", fade));
    CHECK(near(fade(.5), std::sqrt(.5 * 1.5)));

    /* Head start: starts there, ends at 1. */
    channel_t ch{317, c, 0.37};
    CHECK(near(ch.progress(0), 0.37));
    CHECK(near(ch.progress(317), 1.0));
    CHECK(near(ch.progress(1000), 1.0));
    CHECK(!ch.done(316.9) && ch.done(317));

    /* Zero duration jumps to the end. */
    channel_t instant{0, c, 0};
    CHECK(near(instant.progress(0), 1.0) && instant.done(0));

    /* The clock starts one frame in, then follows real time. */
    kinetic::clock_t clk;
    CHECK(near(clk.elapsed(5000.0, 16.0), 16.0));
    CHECK(near(clk.elapsed(5010.0, 16.0), 26.0));
    kinetic::clock_t noskip;
    CHECK(near(noskip.elapsed(5000.0, 0.0), 0.0));

    if (failures)
    {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }

    std::printf("all curve tests passed\n");
    return 0;
}
