#pragma once
#include "replay.hpp"
#include <deque>
#include <stdexcept>
namespace slambin {
// Algorithm-side policy. Delay images/scans until IMU covers their requested endpoint.
// Input is a single clock domain with exactly one IMU. No timestamps or data are changed.
class ImuCoverage {
    struct Pending {
        Record record;
        Payload payload;
        ns endpoint, begin;
        u64 bytes;
    };
    std::deque<Pending> queue;
    std::optional<ns> first, last;
    AlgorithmInput sink;
    u64 bytes = 0, limit;
    std::string imuId;
    bool flush() {
        while (!queue.empty() && last && *last >= queue.front().endpoint) {
            auto &m = queue.front();
            if (*first > m.begin)
                ++missingBefore;
            if (!sink(m.record, m.payload))
                return false;
            bytes -= m.bytes;
            queue.pop_front();
        }
        return true;
    }

  public:
    u64 missingBefore = 0;
    explicit ImuCoverage(AlgorithmInput target, u64 budget = 256ull << 20)
        : sink(std::move(target)), limit(budget) {}
    bool feed(const Record &r, const Payload &data, ns endpoint, std::optional<ns> begin = {}) {
        if (std::holds_alternative<Imu>(data)) {
            if (!first) {
                imuId = r.channel().id;
                first = r.t;
            }
            if ((last && *last > r.t) || imuId != r.channel().id)
                throw std::invalid_argument("requires one time-ordered IMU");
            last = r.t;
            return sink(r, data) && flush();
        }
        if (endpoint < r.t || (begin && *begin > r.t))
            throw std::invalid_argument("coverage endpoint precedes measurement");
        auto n = std::holds_alternative<Image>(data) ? std::get<Image>(data).pixels.size
                                                     : std::get<Cloud>(data).points.size;
        if (n > limit - bytes || queue.size() >= 4096)
            throw std::runtime_error("IMU coverage queue budget exceeded");
        queue.push_back({r, data, endpoint, begin.value_or(r.t), n});
        bytes += n;
        return flush();
    }
    u64 awaitingImu() const { return queue.size(); }
};
} // namespace slambin
