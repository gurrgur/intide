#pragma once

/*
 * Run slow work (disk reads, SVG parsing) off Wayfire's main thread.
 *
 * post(work, done): work() runs on one worker thread, in order; done() runs afterwards on
 * the main loop. Work must not touch scene, view or output objects. Callbacks still
 * pending when the owner is destroyed are dropped; the destructor waits for the job that
 * is running.
 */

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#include <sys/eventfd.h>
#include <unistd.h>

#include <wayfire/core.hpp>

extern "C" {
#include <wayland-server-core.h>
}

namespace wfde
{
class background_jobs_t
{
  public:
    background_jobs_t()
    {
        event_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        source   = wl_event_loop_add_fd(wf::get_core().ev_loop, event_fd, WL_EVENT_READABLE,
            &background_jobs_t::on_ready, this);
        worker = std::thread([this] { run(); });
    }

    ~background_jobs_t()
    {
        {
            std::lock_guard lock{mutex};
            stopping = true;
            queue.clear();
        }

        wake.notify_all();
        worker.join();
        wl_event_source_remove(source);
        close(event_fd);
    }

    background_jobs_t(const background_jobs_t&) = delete;
    background_jobs_t& operator =(const background_jobs_t&) = delete;

    void post(std::function<void()> work, std::function<void()> done)
    {
        {
            std::lock_guard lock{mutex};
            queue.push_back({std::move(work), std::move(done)});
        }

        wake.notify_one();
    }

  private:
    struct job_t
    {
        std::function<void()> work, done;
    };

    std::mutex mutex;
    std::condition_variable wake;
    std::deque<job_t> queue;
    std::deque<std::function<void()>> finished;
    bool stopping = false;
    std::thread worker;
    int event_fd = -1;
    wl_event_source *source = nullptr;

    void run()
    {
        std::unique_lock lock{mutex};
        while (true)
        {
            wake.wait(lock, [this] { return stopping || !queue.empty(); });
            if (stopping)
            {
                return;
            }

            auto job = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            job.work();
            lock.lock();
            if (stopping)
            {
                return;
            }

            finished.push_back(std::move(job.done));
            uint64_t one = 1;
            [[maybe_unused]] auto written = write(event_fd, &one, sizeof(one));
        }
    }

    static int on_ready(int fd, uint32_t, void *data)
    {
        uint64_t count;
        [[maybe_unused]] auto got = read(fd, &count, sizeof(count));
        auto self = static_cast<background_jobs_t*>(data);
        std::deque<std::function<void()>> done;
        {
            std::lock_guard lock{self->mutex};
            done.swap(self->finished);
        }

        for (auto& callback : done)
        {
            if (callback)
            {
                callback();
            }
        }

        return 0;
    }
};
}
