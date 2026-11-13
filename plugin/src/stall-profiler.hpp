#pragma once

/*
 * Finds what keeps Wayfire's main thread from its event loop (wfde/stall-profile).
 *
 * While the main thread is idle it sits in epoll_wait. A sampler thread checks
 * /proc/self/task/<main>/syscall every millisecond; whenever the main thread is
 * anywhere else (on the CPU, or blocked in another system call such as a GPU wait,
 * a file read or a D-Bus round trip) it interrupts it with SIGPROF and records its
 * stack and system call. A busy stretch longer than the threshold is a stall; its
 * samples are appended to the log, with /proc/self/maps for symbolizing them
 * (dev/stall-report.py).
 *
 * Diagnostics only: off unless started, and the signal can turn a few
 * non-restartable system calls of the main thread into EINTR, which wlroots,
 * libwayland and Mesa retry.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace wfde
{
class stall_profiler_t
{
  public:
    static constexpr int MAX_DEPTH = 64;
    static constexpr size_t MAX_SAMPLES = 4000; // per stall; longer stalls are only timed

    ~stall_profiler_t()
    {
        stop();
    }

    bool running() const
    {
        return thread.joinable();
    }

    /* Call on the main thread. */
    std::string start(const std::string& path, int threshold_ms, int period_us)
    {
        if (running())
        {
            return "already running";
        }

        log = std::fopen(path.c_str(), "a");
        if (!log)
        {
            return "cannot open " + path + ": " + std::strerror(errno);
        }

        main_tid    = (pid_t)syscall(SYS_gettid);
        main_thread = pthread_self();
        threshold   = std::chrono::milliseconds(std::max(1, threshold_ms));
        period = std::chrono::microseconds(std::clamp(period_us, 200, 20000));
        stall_count = 0;

        // backtrace() loads the unwinder on first use: never for the first time in a signal handler.
        void *warm[4];
        backtrace(warm, 4);

        struct sigaction sa{};
        sa.sa_sigaction = &stall_profiler_t::on_signal;
        sa.sa_flags     = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGPROF, &sa, &old_action);

        std::fprintf(log, "# wfde stall profile: pid %d, main thread %d, threshold %d ms, period %d us\n",
            getpid(), main_tid, (int)threshold.count(), (int)period.count());
        if (FILE *maps = std::fopen("/proc/self/maps", "r"))
        {
            char line[4096];
            while (std::fgets(line, sizeof(line), maps))
            {
                std::fprintf(log, "M %s", line);
            }

            std::fclose(maps);
        }

        std::fflush(log);
        stopping = false;
        origin   = clock::now();
        thread   = std::thread([this] { run(); });
        return "";
    }

    /* Call on the main thread (it must not be waiting for a sample). */
    void stop()
    {
        if (!running())
        {
            return;
        }

        stopping = true;
        thread.join();
        sigaction(SIGPROF, &old_action, nullptr);
        std::fprintf(log, "# stopped after %zu stalls\n", stall_count.load());
        std::fclose(log);
        log = nullptr;
    }

    size_t stalls() const
    {
        return stall_count;
    }

  private:
    using clock = std::chrono::steady_clock;

    struct slot_t
    {
        std::atomic<int> done{0};
        int depth = 0;
        void *pcs[MAX_DEPTH];
    };

    struct sample_t
    {
        double t_ms;
        long syscall_nr; // -2: on the CPU, -1: blocked outside a system call
        int depth;
        void *pcs[MAX_DEPTH];
    };

    static inline std::atomic<slot_t*> current_slot{nullptr};

    static void on_signal(int, siginfo_t*, void*)
    {
        const int saved_errno = errno;
        if (slot_t *slot = current_slot.load(std::memory_order_acquire))
        {
            slot->depth = backtrace(slot->pcs, MAX_DEPTH);
            slot->done.store(1, std::memory_order_release);
        }

        errno = saved_errno;
    }

    /* The main thread's system call: -2 running, -1 blocked otherwise, or its number. */
    long main_state() const
    {
        char path[64], buf[128];
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/syscall", main_tid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
        {
            return -3;
        }

        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0)
        {
            return -3;
        }

        buf[n] = 0;
        if (std::strncmp(buf, "running", 7) == 0)
        {
            return -2;
        }

        return std::strtol(buf, nullptr, 10);
    }

    static bool is_idle(long nr)
    {
        return nr == SYS_epoll_wait || nr == SYS_epoll_pwait
#ifdef SYS_epoll_pwait2
               || nr == SYS_epoll_pwait2
#endif
        ;
    }

    double ms(clock::time_point t) const
    {
        return std::chrono::duration<double, std::milli>(t - origin).count();
    }

    void run()
    {
        std::vector<sample_t> samples;
        samples.reserve(MAX_SAMPLES);
        slot_t slot;
        bool busy = false;
        clock::time_point busy_since;
        size_t untimed = 0;

        while (!stopping)
        {
            std::this_thread::sleep_for(period);
            const long nr  = main_state();
            const auto now = clock::now();
            if ((nr == -3) || is_idle(nr))
            {
                if (busy && (now - busy_since >= threshold))
                {
                    write_stall(busy_since, now, samples, untimed);
                }

                busy = false;
                samples.clear();
                untimed = 0;
                continue;
            }

            if (!busy)
            {
                busy = true;
                busy_since = now;
            }

            if (samples.size() >= MAX_SAMPLES)
            {
                ++untimed;
                continue;
            }

            // Interrupt the main thread and wait (briefly) for its stack.
            slot.done.store(0, std::memory_order_relaxed);
            current_slot.store(&slot, std::memory_order_release);
            pthread_kill(main_thread, SIGPROF);
            const auto deadline = clock::now() + std::chrono::milliseconds(5);
            while (!slot.done.load(std::memory_order_acquire) && clock::now() < deadline)
            {
                std::this_thread::yield();
            }

            current_slot.store(nullptr, std::memory_order_release);
            if (!slot.done.load(std::memory_order_acquire))
            {
                // Still running the handler (or never got it): don't reuse the slot yet.
                while (!slot.done.load(std::memory_order_acquire) && !stopping)
                {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                }

                continue;
            }

            sample_t s;
            s.t_ms = ms(now);
            s.syscall_nr = nr;
            s.depth = slot.depth;
            std::memcpy(s.pcs, slot.pcs, sizeof(void*) * slot.depth);
            samples.push_back(s);
        }
    }

    void write_stall(clock::time_point from, clock::time_point to, const std::vector<sample_t>& samples,
        size_t untimed)
    {
        ++stall_count;
        std::fprintf(log, "E %.1f %.1f %zu %zu\n", ms(from), ms(to) - ms(from), samples.size(), untimed);
        for (const auto& s : samples)
        {
            std::fprintf(log, "S %.1f %ld", s.t_ms, s.syscall_nr);
            // All frames: the report drops the handler and the signal trampoline.
            for (int i = 0; i < s.depth; ++i)
            {
                std::fprintf(log, " %p", s.pcs[i]);
            }

            std::fputc('\n', log);
        }

        std::fflush(log);
    }

    FILE *log = nullptr;
    pid_t main_tid = 0;
    pthread_t main_thread{};
    std::chrono::milliseconds threshold{10};
    std::chrono::microseconds period{1000};
    std::atomic<bool> stopping{false};
    std::atomic<size_t> stall_count{0};
    clock::time_point origin;
    struct sigaction old_action{};
    std::thread thread;
};
}
