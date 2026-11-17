#include "render-budget.hpp"
#include <cassert>
#include <vector>
#include <limits>

int main()
{
    constexpr int64_t presented = 1'000'000'000;
    constexpr int64_t refresh = 8'333'333;
    auto plan = wf::render_budget_schedule(presented, presented, refresh, 2, 5);
    assert(plan.repaint_ns == presented + refresh - 2'000'000);
    assert(plan.callback_ns == presented + refresh - 7'000'000);
    assert(plan.presentation_target_ns == presented + refresh);

    auto fractional = wf::render_budget_schedule(presented, presented, refresh, 1.25, 3.75);
    assert(fractional.repaint_ns == presented + refresh - 1'250'000);
    assert(fractional.callback_ns == presented + refresh - 5'000'000);
    auto fine = wf::render_budget_schedule(presented, presented, refresh, 0.0000015, 0.000001);
    assert(fine.repaint_ns == presented + refresh - 2);
    assert(fine.callback_ns == presented + refresh - 3);
    for (double invalid : {std::numeric_limits<double>::quiet_NaN(),
                          std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity()})
    {
        auto fallback = wf::render_budget_schedule(presented, presented, refresh, invalid, 2.5);
        assert(fallback.repaint_ns == presented && fallback.callback_ns == presented);
        fallback = wf::render_budget_schedule(presented, presented, refresh, 2.5, invalid);
        assert(fallback.repaint_ns == presented && fallback.callback_ns == presented);
    }

    // Real DRM trace: reported presentation was ~0.41 ms ahead of receipt.
    auto estimated = wf::render_budget_schedule(presented, presented + 410'783, refresh, 2, 4);
    assert(estimated.repaint_ns == presented + 410'783 + refresh - 2'000'000);
    assert(estimated.callback_ns == presented + 410'783 + refresh - 6'000'000);
    assert(estimated.repaint_ns - estimated.callback_ns == 4'000'000);
    assert(estimated.presentation_target_ns - estimated.repaint_ns == 2'000'000);
    assert(estimated.repaint_ns > presented);
    auto boundary = wf::render_budget_schedule(presented, presented + refresh / 2, refresh, 2, 4);
    assert(boundary.repaint_ns > presented);

    // Event-loop work doesn't shift the shared presentation target.
    auto late = wf::render_budget_schedule(presented + 500'000, presented, refresh, 2, 5);
    assert(late.callback_ns == plan.callback_ns && late.repaint_ns == plan.repaint_ns);
    auto early_callback = wf::render_budget_schedule(presented, presented, refresh, 2, 20);
    assert(early_callback.callback_ns == presented);
    assert(early_callback.repaint_ns == plan.repaint_ns);
    auto no_headroom = wf::render_budget_schedule(presented, presented, refresh, 20, 5);
    assert(no_headroom.callback_ns == presented && no_headroom.repaint_ns == presented);
    auto early = wf::render_budget_schedule(presented, presented, refresh, 1.25, -1);
    assert(early.callback_ns == presented);
    assert(early.repaint_ns == presented + refresh - 1'250'000);
    auto disabled = wf::render_budget_schedule(presented, presented, refresh, -1, 3.75);
    assert(disabled.callback_ns == presented && disabled.repaint_ns == presented);

    auto zero_client = wf::render_budget_schedule(presented, presented, refresh, 2, 0);
    assert(zero_client.callback_ns == zero_client.repaint_ns);
    auto zero_compositor = wf::render_budget_schedule(presented, presented, refresh, 0, 5);
    assert(zero_compositor.repaint_ns == presented + refresh);

    // Startup, VRR/unknown refresh, idle, clock mismatch, missed deadline.
    for (auto args : std::vector<std::pair<int64_t, int64_t>>{
        {0, refresh}, {presented, 0}, {presented, -1},
        {presented - refresh, refresh}, {presented + refresh / 2 + 1, refresh}})
    {
        auto fallback = wf::render_budget_schedule(presented, args.first, args.second, 2, 5);
        assert(fallback.callback_ns == presented && fallback.repaint_ns == presented);
    }

    wf::adaptive_render_budget_t adaptive;
    int64_t time = presented;
    const double period_ms = double(refresh) / 1'000'000;
    assert(adaptive.effective_budget(time, refresh, 1.25, true) == period_ms);
    double effective = period_ms;
    for (int i = 0; i < 500; ++i)
    {
        time += refresh;
        effective = adaptive.effective_budget(time, refresh, 1.25, true);
        assert(effective >= 1.25 && effective <= period_ms);
    }
    assert(effective == 1.25); // Stable cadence reaches the fractional configured minimum.
    time += 2 * refresh;
    effective = adaptive.effective_budget(time, refresh, 1.25, true);
    assert(effective == 2.25);
    auto adapted = wf::render_budget_schedule(time, time, refresh, effective, 3.75);
    assert(adapted.repaint_ns - adapted.callback_ns == 3'750'000);
    assert(adapted.presentation_target_ns - adapted.repaint_ns == 2'250'000);
    time += 2 * refresh;
    assert(adaptive.effective_budget(time, refresh, 1.25, true) == 4.25);
    time += 2 * refresh;
    assert(adaptive.effective_budget(time, refresh, 1.25, true) == 8.25);
    time += 2 * refresh;
    assert(adaptive.effective_budget(time, refresh, 1.25, true) == period_ms);
    for (int i = 0; i < 3000; ++i)
    {
        time += refresh;
        effective = adaptive.effective_budget(time, refresh, 1.25, true);
        assert(effective >= 1.25 && effective <= period_ms);
    }
    assert(effective == 1.25);
    adaptive.skip_frame();
    time += 100 * refresh;
    assert(adaptive.effective_budget(time, refresh, 1.25, true) == 1.25);
    assert(adaptive.effective_budget(time, refresh, 2.5, true) == period_ms); // Config change resets.
    assert(adaptive.effective_budget(time, refresh, 2.5, false) == 2.5);
    assert(adaptive.effective_budget(time, refresh, 2.5, true) == period_ms); // Re-enabling resets.
    assert(adaptive.effective_budget(time, refresh / 2, 2.5, true) == double(refresh / 2) / 1'000'000);
    assert(adaptive.effective_budget(time, 0, 2.5, true) == 2.5);
    assert(adaptive.effective_budget(time, refresh, -1, true) == -1);
    assert(adaptive.effective_budget(time, refresh, 20, true) == 20);

    auto *loop = wl_event_loop_create();
    assert(loop);
    int calls = 0;
    {
        wf::render_budget_timer_t timer;
        assert(timer.set_deadline(loop, wf::render_budget_now() + 1'000'000, [&] { ++calls; }));
        assert(wl_event_loop_dispatch(loop, 100) == 0);
        assert(calls == 1);
        assert(wl_event_loop_dispatch(loop, 0) == 0);
        assert(calls == 1); // One-shot.

        assert(timer.set_deadline(loop, wf::render_budget_now() + 1'000'000, [&] { ++calls; }));
        timer.disconnect();
        assert(wl_event_loop_dispatch(loop, 5) == 0);
        assert(calls == 1);

        assert(timer.set_deadline(loop, wf::render_budget_now() + 1'000'000, [&] { calls += 100; }));
        assert(timer.set_deadline(loop, wf::render_budget_now() + 1'000'000, [&] { ++calls; }));
        assert(wl_event_loop_dispatch(loop, 100) == 0);
        assert(calls == 2); // Rearming cancels stale callback.
        assert(timer.set_deadline(loop, wf::render_budget_now() + 1'000'000, [&] { ++calls; }));
    }

    assert(wl_event_loop_dispatch(loop, 5) == 0);
    assert(calls == 2); // Destruction cancels pending callback.
    wl_event_loop_destroy(loop);
}
