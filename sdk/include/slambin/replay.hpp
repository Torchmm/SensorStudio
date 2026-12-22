#pragma once
#include "reader.hpp"
#include <variant>
#include <mutex>
#include <condition_variable>
#include <chrono>
namespace slambin {
using Payload = std::variant<Imu, Image, Cloud>;
// One control per playback. Calls may originate from another thread.
class Playback {
    std::mutex mutex;
    std::condition_variable changed;
    bool paused = false, stopped = false, reset = true;
    unsigned steps = 0;
    double speed;
    std::chrono::steady_clock::time_point base;
    ns start = 0;

  public:
    explicit Playback(double rate = 1);
    void pause();
    void resume();
    void step();
    void cancel();
    bool wait(ns t, u64 &late);
};
struct Options {
    unsigned workers = 1, maxInFlight = 8;
    u64 budget = 1ull << 30;
    std::shared_ptr<Playback> playback;
};
struct Report {
    u64 delivered = 0, peak = 0, peakBytes = 0, late = 0;
    double ms = 0;
    bool cancelled = false;
};
using Receiver = std::function<bool(const Record &, const Payload &)>;
Report replay(Cursor, Options, const Receiver &);
struct AlgorithmInput {
    std::function<bool(const Record &, const Imu &)> imu;
    std::function<bool(const Record &, const Image &)> camera;
    std::function<bool(const Record &, const Cloud &)> lidar;
    bool operator()(const Record &, const Payload &) const;
};
} // namespace slambin
