#pragma once

/**
 * Easing curves and animation timing. Pure math, no Wayfire dependencies, so
 * it can be tested on its own.
 */
#include <algorithm>
#include <cmath>
#include <string>

namespace kinetic
{
/**
 * An easing curve, named like CSS/Qt curves: "linear", "out-expo",
 * "in-cubic", "in-out-sine", ... Kinds: sine, quad, cubic, quart, quint,
 * expo, circ.
 */
struct curve_t
{
    enum kind_t { LINEAR, SINE, QUAD, CUBIC, QUART, QUINT, EXPO, CIRC, WINDOW_OPEN, WINDOW_CLOSE };
    enum dir_t { IN, OUT, IN_OUT };

    kind_t kind = EXPO;
    dir_t dir   = OUT;

    /* Parse a curve name. Returns false (and leaves out-expo) if unknown. */
    static bool parse(const std::string& name, curve_t& out)
    {
        out = curve_t{};
        std::string rest = name;
        dir_t dir = OUT;
        if (rest == "window-open" || rest == "window-close")
        {
            out.kind = rest == "window-open" ? WINDOW_OPEN : WINDOW_CLOSE;
            out.dir = IN;
            return true;
        }

        if (rest == "linear")
        {
            out.kind = LINEAR;
            return true;
        }

        if (rest.rfind("in-out-", 0) == 0)
        {
            dir = IN_OUT, rest = rest.substr(7);
        } else if (rest.rfind("out-", 0) == 0)
        {
            dir = OUT, rest = rest.substr(4);
        } else if (rest.rfind("in-", 0) == 0)
        {
            dir = IN, rest = rest.substr(3);
        } else
        {
            return false;
        }

        static const std::pair<const char*, kind_t> kinds[] = {
            {"sine", SINE}, {"quad", QUAD}, {"cubic", CUBIC}, {"quart", QUART},
            {"quint", QUINT}, {"expo", EXPO}, {"circ", CIRC},
        };
        for (auto& [n, k] : kinds)
        {
            if (rest == n)
            {
                out.kind = k;
                out.dir  = dir;
                return true;
            }
        }

        return false;
    }

    /* Ease-in shape of the curve on [0, 1]: 0 -> 0, 1 -> 1. */
    double ease_in(double x) const
    {
        switch (kind)
        {
          case LINEAR:
            return x;

          case SINE:
            return 1.0 - std::cos(x * M_PI / 2.0);

          case QUAD:
            return x * x;

          case CUBIC:
            return x * x * x;

          case QUART:
            return x * x * x * x;

          case QUINT:
            return x * x * x * x * x;

          case EXPO:
            /* Normalized so it really starts at 0 (the textbook 2^(10x-10)
             * starts at 1/1024). */
            return (std::pow(2.0, 10.0 * x) - 1.0) / 1023.0;

          case CIRC:
            return 1.0 - std::sqrt(std::max(0.0, 1.0 - x * x));

          case WINDOW_OPEN:
          case WINDOW_CLOSE:
          {
            if (x <= 0 || x >= 1) return x;
            const double x1 = kind == WINDOW_OPEN ? 0.1 : 0.0;
            const double x2 = kind == WINDOW_OPEN ? 0.2 : 0.58;
            const double y1 = kind == WINDOW_OPEN ? 0.9 : 0.0;
            double low = 0, high = 1, t = x;
            // CSS curves require solving x(t) before evaluating y(t).
            for (int i = 0; i < 32; ++i)
            {
                t = (low + high) / 2;
                double s = 1 - t;
                double value = 3 * s * s * t * x1 + 3 * s * t * t * x2 + t * t * t;
                if (value < x) low = t; else high = t;
            }
            double s = 1 - t;
            return 3 * s * s * t * y1 + 3 * s * t * t + t * t * t;
          }
        }

        return x;
    }

    double operator ()(double x) const
    {
        x = std::clamp(x, 0.0, 1.0);
        switch (dir)
        {
          case IN:
            return ease_in(x);

          case OUT:
            return 1.0 - ease_in(1.0 - x);

          case IN_OUT:
            return x < 0.5 ? ease_in(2.0 * x) / 2.0 : 1.0 - ease_in(2.0 - 2.0 * x) / 2.0;
        }

        return x;
    }
};

/**
 * One animated quantity: its progress goes from @head_start to 1 along
 * @curve over @duration_ms.
 *
 * A head start skips the first part of the movement, e.g. 0.37 starts the
 * animation 37% of the way in (and eases the rest).
 */
struct channel_t
{
    double duration_ms = 0;
    curve_t curve;
    double head_start = 0;

    double progress(double elapsed_ms) const
    {
        if (duration_ms <= 0)
        {
            return 1.0;
        }

        return head_start + (1.0 - head_start) * curve(elapsed_ms / duration_ms);
    }

    bool done(double elapsed_ms) const
    {
        return elapsed_ms >= duration_ms;
    }
};

/**
 * Animation clock that never shows the start state.
 *
 * The start state is what's already on screen when the animation is
 * triggered, so rendering it again only adds a frame of latency. Instead,
 * the first frame shows the animation one frame interval in, i.e. the first
 * frame where it would have visibly moved. After that it follows real time.
 */
struct clock_t
{
    bool started = false;
    double start_ms = 0;

    /* Elapsed animation time at @now_ms. The first call starts the clock and
     * returns @skip_ms (one frame interval, or 0 to disable skipping). */
    double elapsed(double now_ms, double skip_ms)
    {
        if (!started)
        {
            started  = true;
            start_ms = now_ms - skip_ms;
        }

        return now_ms - start_ms;
    }
};

inline double lerp(double a, double b, double t)
{
    return a + (b - a) * t;
}
}
