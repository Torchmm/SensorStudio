// Independent four-camera consumer. No ROS, Qt or OpenCV dependency.
#include <slambin/orbvi.hpp>
#include "entry.hpp"
#include <iostream>

static int run(int argc, char **argv) try {
    using namespace slambin;
    if (argc != 2 && argc != 6 && argc != 7)
        throw std::invalid_argument("sbin_orbvi FILE [cam0 cam1 cam2 cam3 [imu0]]");
    Reader reader(std::filesystem::u8path(argv[1]));
    auto ids = orbvi::defaultCameras;
    if (argc >= 6)
        for (unsigned i = 0; i < ids.size(); ++i)
            ids[i] = argv[i + 2];
    u64 count = 0, bytes = 0, planes = 0;
    Json report;
    u64 samples = 0;
    std::optional<ns> last;
    auto checkTime = [&](ns t) {
        if (last && t < *last)
            throw std::runtime_error("non-monotonic delivery");
        last = t;
    };
    auto onGroup = [&](const orbvi::Group &group) {
        checkTime(group.frames[0].t);
        if (!count) {
            report["first_sequence"] = group.metadata.at("group_sequence");
            report["first_ordinal"] = std::to_string(group.frames[0].ordinal);
            report["first_header_ns"] = std::to_string(group.frames[0].header_ns.value());
        }
        for (auto &frame : group.frames) {
            auto layout = frame.layout();
            auto buffer = frame.stored();
            auto rgb = decodeImage(buffer, layout);
            if (rgb.encoding != "rgb8" || rgb.stride != rgb.width * 3)
                throw std::runtime_error("invalid RGB frame");
            if (layout.at("codec") == "nv12") {
                auto p = orbvi::planes(buffer, layout);
                if (p.y.width != rgb.width || p.y.height != rgb.height)
                    throw std::runtime_error("invalid Y plane");
                if (!count)
                    report["first_y"].push_back(p.y.pixels.data()[0]);
                ++planes;
            }
            if (!count)
                report["first_rgb"].push_back({rgb.pixels.data()[0], rgb.pixels.data()[1],
                                               rgb.pixels.data()[2]});
            bytes += buffer.size;
        }
        ++count;
        return true;
    };
    if (argc == 7)
        orbvi::scan(reader, onGroup, ids, argv[6], [&](const Imu &sample) {
            checkTime(sample.t);
            if (!samples)
                report["first_accel"] = sample.accel;
            ++samples;
            return true;
        });
    else
        orbvi::scan(reader, onGroup, ids);
    report["imu"] = samples;
    report["groups"] = count;
    report["images"] = count * 4;
    report["nv12_frames"] = planes;
    report["stored_bytes"] = std::to_string(bytes);
    std::cout << report.dump() << '\n';
    return count ? 0 : 1;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
