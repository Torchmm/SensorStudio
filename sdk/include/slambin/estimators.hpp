#pragma once
#include "algorithm.hpp"
#include "fields.hpp"
#include <map>
#include <set>
namespace slambin {
enum class Pipeline { VinsFusion, FastLio, PaLvio };
struct Roles {
    std::string imu;
    std::map<std::string, unsigned> cameras;
    std::string lidar;
    // Opt in only when point and selected times share a clock.
    bool coverPointTimes = false;
};
struct ScanWindow {
    ns first, last;
};
inline ScanWindow pointWindow(const CloudFields &v, const Record &r) {
    ScanWindow bounds{INT64_MAX, INT64_MIN};
    if (!v.width || !v.height)
        throw std::invalid_argument("empty scan has no point time bounds");
    for (u64 i = 0; i < v.width * v.height; ++i) {
        auto t = v.absoluteTime(i, r);
        if (!t.value)
            throw std::invalid_argument(t.reason);
        bounds.first = std::min(bounds.first, *t.value);
        bounds.last = std::max(bounds.last, *t.value);
    }
    return bounds;
}
struct Delivery {
    Report playback;
    u64 missingBefore, awaitingImu;
};
// A fresh call builds a fresh queue. Receiver must retain an owner for any queued view.
// Methods return false to stop replay. No interpolation, clock conversion or calibration.
template <Pipeline mode, class Target>
Delivery deliver(const Reader &db, const Roles &roles, Target &target, Options options = {},
                 u64 budget = 256ull << 20) {
    std::vector<std::string> ids;
    std::string clock;
    auto add = [&](const std::string &id, std::set<Kind> allowed) {
        for (auto &c : db.channels())
            if (c.id == id && allowed.count(c.kind) && c.count) {
                auto domain = c.meta.value("clock_id", "");
                if (domain.empty() || (!clock.empty() && clock != domain))
                    throw std::invalid_argument("unknown or incompatible clock for " + id);
                clock = domain;
                ids.push_back(id);
                return;
            }
        throw std::invalid_argument("missing, empty or incompatible channel " + id);
    };
    add(roles.imu, {Kind::Imu});
    AlgorithmInput sink;
    sink.imu = [&](const Record &r, const Imu &v) { return target.inputIMU(r, v); };
    if constexpr (mode != Pipeline::FastLio) {
        if (roles.cameras.empty())
            throw std::invalid_argument("camera role required");
        std::set<unsigned> used;
        for (auto &c : roles.cameras) {
            if (!used.insert(c.second).second)
                throw std::invalid_argument("duplicate camera ID");
            add(c.first, {Kind::Image, Kind::Jxl});
        }
        sink.camera = [&](const Record &r, const Image &v) {
            return target.inputImage(roles.cameras.at(r.channel().id), r, v);
        };
    }
    std::deque<std::optional<ScanWindow>> scans;
    if constexpr (mode != Pipeline::VinsFusion) {
        add(roles.lidar, {Kind::PointCloud2, Kind::Livox});
        sink.lidar = [&](const Record &r, const Cloud &v) {
            auto times = scans.front();
            scans.pop_front();
            return target.inputScan(r, v, times);
        };
    }
    ImuCoverage coverage(sink, budget);
    auto report = replay(db.query(ids), options, [&](const Record &r, const Payload &v) {
        ns start = r.t, end = r.t;
        if (auto scan = std::get_if<Cloud>(&v)) {
            std::optional<ScanWindow> bounds;
            if (roles.coverPointTimes) {
                bounds = pointWindow(CloudFields(*scan), r);
                start = std::min(start, bounds->first);
                end = std::max(end, bounds->last);
            }
            scans.push_back(bounds);
        }
        return coverage.feed(r, v, end, start);
    });
    return {report, coverage.missingBefore, coverage.awaitingImu()};
}
} // namespace slambin
