#include <slambin/algorithm.hpp>
#include <iostream>
#include <map>
#include <set>
#include <zlib.h>
#include "entry.hpp"
using namespace slambin;
struct Summary {
    u64 count = 0;
    ns first = 0, last = 0;
    uLong crc = 0;
    void add(const Record &r, const Byte *data, size_t size) {
        if (!count++)
            first = r.t;
        last = r.t;
        crc = crc32(crc, data, unsigned(size));
    }
};
// Replace the three typed methods with estimator calls. Retain Image/Cloud owners if queued.
struct ReceiverExample {
    std::map<std::string, Summary> summary;
    void inputIMU(const Record &r, const Imu &m) {
        if (m.t != r.t)
            throw std::runtime_error("IMU time mismatch");
        auto bytes = r.stored();
        summary[r.channel().id].add(r, bytes.data(), bytes.size);
    }
    void inputImage(const Record &r, const Image &image) {
        summary[r.channel().id].add(r, image.pixels.data(), image.pixels.size);
    }
    void inputScan(const Record &r, const Cloud &cloud) {
        summary[r.channel().id].add(r, cloud.points.data(), cloud.points.size);
    }
};
static int run(int argc, char **argv) try {
    if (argc < 3 || argc > 6)
        throw std::invalid_argument(
            "sbin_input FILE inertial|visual|lidar|vio|lio|lvio [imu_id camera_id lidar_id]");
    Reader db(std::filesystem::u8path(argv[1]));
    std::string mode = argv[2], imu = argc > 3 ? argv[3] : "imu0",
                cam = argc > 4 ? argv[4] : "cam0", lidar = argc > 5 ? argv[5] : "lidar0";
    bool fusion = mode == "vio" || mode == "lio" || mode == "lvio";
    std::vector<std::string> ids;
    auto role = [&](std::string id, std::set<Kind> kinds) {
        for (auto &c : db.channels())
            if (c.id == id && kinds.count(c.kind)) {
                ids.push_back(id);
                return;
            }
        throw std::invalid_argument("missing or incompatible channel " + id);
    };
    if (fusion || mode == "inertial")
        role(imu, {Kind::Imu});
    if (mode == "visual" || mode == "vio" || mode == "lvio")
        role(cam, {Kind::Image, Kind::Jxl});
    if (mode == "lidar" || mode == "lio" || mode == "lvio")
        role(lidar, {Kind::PointCloud2, Kind::Livox});
    if (ids.empty())
        throw std::invalid_argument("unknown input mode");
    ReceiverExample estimator;
    AlgorithmInput sink;
    sink.imu = [&](auto &r, auto &m) {
        estimator.inputIMU(r, m);
        return true;
    };
    sink.camera = [&](auto &r, auto &m) {
        estimator.inputImage(r, m);
        return true;
    };
    sink.lidar = [&](auto &r, auto &m) {
        estimator.inputScan(r, m);
        return true;
    };
    ImuCoverage coverage(sink);
    auto rpt = replay(db.query(ids), {4, 8}, [&](const Record &r, const Payload &data) {
        // VIO, LIO and LVIO examples use the record's selected timestamp.
        // A scan-end estimator must supply its own verified endpoint from the scan fields.
        return fusion ? coverage.feed(r, data, r.t) : sink(r, data);
    });
    auto stats = db.stats();
    Json output = {
        {"mode", mode},
        {"read", rpt.delivered},
        {"awaiting_imu", coverage.awaitingImu()},
        {"missing_before", coverage.missingBefore},
        {"decoded", {{"imu", stats.imu}, {"image", stats.images}, {"cloud", stats.clouds}}}};
    for (auto &pair : estimator.summary) {
        auto &s = pair.second;
        output["channels"][pair.first] = {{"count", s.count},
                                          {"first_ns", std::to_string(s.first)},
                                          {"last_ns", std::to_string(s.last)},
                                          {"crc32", s.crc}};
    }
    std::cout << output.dump() << std::endl;
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
