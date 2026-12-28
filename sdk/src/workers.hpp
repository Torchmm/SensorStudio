#pragma once
#include "internal.hpp"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

namespace slambin::detail {
// Reserve stored + temporary + decoded data. Library scratch and consumer copies are external.
inline u64 estimate(const Record &r) {
    auto k = r.channel().kind;
    if (k == Kind::Imu)
        return 112;
    auto a = r.layout();
    u64 bytes = max_frame / 2;
    if (k == Kind::PointCloud2)
        bytes = product(number(a, "row_step"), number(a, "height"));
    else if (k == Kind::Livox)
        bytes = product(number(a, "point_num"), 19);
    else if (a.contains("height") && a.contains("width")) {
        auto h = number(a, "height");
        bytes = product(h, std::max<u64>(a.value("step", 0u), u64(number(a, "width")) * 8),
                        UINT64_MAX / 4);
    }
    return r.storedSize() + 2 * bytes;
}
template <class T> class Workers {
    using Task = std::packaged_task<T()>;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Task> jobs;
    bool stop = false;
    std::vector<std::thread> threads;
    void loop() {
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ready.wait(lock, [&] { return stop || !jobs.empty(); });
                if (jobs.empty())
                    return;
                task = std::move(jobs.front());
                jobs.pop_front();
            }
            task();
        }
    }
    void finish() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
            jobs.clear(); // Drop queued work on early exit. Running tasks are joined.
        }
        ready.notify_all();
        for (auto &t : threads)
            t.join();
    }

  public:
    explicit Workers(int count) {
        try {
            for (int i = 0; i < count; i++)
                threads.emplace_back([this] { loop(); });
        } catch (...) {
            finish();
            throw;
        }
    }
    ~Workers() { finish(); }
    template <class F> std::future<T> submit(F job) {
        Task task(std::move(job));
        auto f = task.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex);
            jobs.push_back(std::move(task));
        }
        ready.notify_one();
        return f;
    }
};
} // namespace slambin::detail
