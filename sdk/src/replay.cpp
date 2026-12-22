#include "slambin/replay.hpp"
#include "internal.hpp"
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <deque>
#include <thread>
namespace slambin {
namespace {
Payload decode(const Record &r) {
    switch (r.channel().kind) {
    case Kind::Imu:
        return r.imu();
#if SBIN_HAS_IMAGES
    case Kind::Image:
    case Kind::Jxl:
        return r.image();
#endif
#if SBIN_HAS_CLOUD
    case Kind::Livox:
    case Kind::PointCloud2:
        return r.cloud();
#endif
    default:
        throw std::runtime_error("decoder disabled: " + r.channel().id);
    }
}
// Reserve stored + temporary + decoded data. Library scratch and consumer copies are external.
u64 estimate(const Record &r) {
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
using Task = std::packaged_task<Payload()>;
class Workers {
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
    std::future<Payload> submit(Record r) {
        Task task([r] { return decode(r); });
        auto f = task.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex);
            jobs.push_back(std::move(task));
        }
        ready.notify_one();
        return f;
    }
};

} // namespace
Playback::Playback(double rate) : speed(rate) {
    check(std::isfinite(rate) && rate > 0, "invalid playback speed");
}
void Playback::pause() {
    std::lock_guard<std::mutex> lock(mutex);
    paused = true;
    steps = 0;
    changed.notify_all();
}
void Playback::resume() {
    std::lock_guard<std::mutex> lock(mutex);
    paused = false;
    steps = 0;
    reset = true;
    changed.notify_all();
}
void Playback::step() {
    std::lock_guard<std::mutex> lock(mutex);
    paused = true;
    ++steps;
    changed.notify_all();
}
void Playback::cancel() {
    std::lock_guard<std::mutex> lock(mutex);
    stopped = true;
    changed.notify_all();
}
bool Playback::wait(ns t, u64 &late) {
    using Clock = std::chrono::steady_clock;
    std::unique_lock<std::mutex> lock(mutex);
    for (;;) {
        if (stopped)
            return false;
        if (paused) {
            if (steps) {
                --steps;
                return true;
            }
            changed.wait(lock);
            continue;
        }
        if (reset) {
            base = Clock::now();
            start = t;
            reset = false;
            return true;
        }
        if (t < start) {
            ++late;
            return true;
        }
        auto delta = double(u64(t) - u64(start)) / speed;
        auto limit =
            std::chrono::duration<double, std::nano>(Clock::time_point::max() - base).count();
        check(delta < limit, "playback duration overflow");
        auto target =
            base + std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ns(delta)));
        if (Clock::now() > target) {
            ++late;
            return true;
        }
        if (changed.wait_until(lock, target) == std::cv_status::timeout)
            return !stopped;
    }
}
Report replay(Cursor cursor, Options options, const Receiver &receive) {
    check(options.workers && options.workers <= 64 && options.maxInFlight,
          "invalid replay options");
    auto start = std::chrono::steady_clock::now();
    Report report;
    std::unique_ptr<Workers> pool;
    struct Entry {
        Record record;
        u64 bytes;
        std::future<Payload> pending;
    };
    std::deque<Entry> queue;
    u64 used = 0;
    auto consume = [&]() {
        auto &e = queue.front();
        if (options.playback && !options.playback->wait(e.record.t, report.late)) {
            report.cancelled = true;
            return;
        }
        auto data = [&]() {
            try {
                return e.pending.valid() ? e.pending.get() : decode(e.record);
            } catch (const std::exception &ex) {
                throw std::runtime_error(e.record.channel().id + " #" +
                                         std::to_string(e.record.ordinal) + ": " + ex.what());
            }
        }();
        ++report.delivered;
        report.cancelled = !receive(e.record, data);
        used -= e.bytes;
        queue.pop_front();
    };
    while (!report.cancelled) {
        auto r = cursor.next();
        if (!r)
            break;
        auto bytes = estimate(*r);
        check(bytes <= options.budget, "frame exceeds replay budget: " + r->channel().id);
        while (!report.cancelled && used > options.budget - bytes)
            consume();
        if (report.cancelled)
            break;
        std::future<Payload> future;
        if (options.workers > 1 && r->channel().kind != Kind::Imu) {
            if (!pool)
                pool = std::make_unique<Workers>(options.workers);
            future = pool->submit(*r);
        }
        queue.push_back({*r, bytes, std::move(future)});
        used += bytes;
        report.peakBytes = std::max(report.peakBytes, used);
        report.peak = std::max<u64>(report.peak, queue.size());
        if (queue.size() >= options.maxInFlight || !pool)
            consume();
    }
    while (!queue.empty() && !report.cancelled)
        consume();
    pool.reset();
    report.ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return report;
}
bool AlgorithmInput::operator()(const Record &r, const Payload &payload) const {
    if (auto m = std::get_if<Imu>(&payload)) {
        check(bool(imu), "missing IMU callback");
        return imu(r, *m);
    }
    if (auto im = std::get_if<Image>(&payload)) {
        check(bool(camera), "missing camera callback");
        return camera(r, *im);
    }
    check(bool(lidar), "missing lidar callback");
    return lidar(r, std::get<Cloud>(payload));
}
} // namespace slambin
