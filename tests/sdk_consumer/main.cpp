// Independent consumer of the SDK. Counts and validates samples, with no estimator or ROS.
#include <slambin/reader.hpp>
#include <iostream>
#include <stdexcept>

#include "entry.hpp"
static int run(int argc, char **argv) try {
    if (argc != 3)
        return 2;
    using namespace slambin;
    Reader reader(std::filesystem::u8path(argv[1]));
    std::string mode = argv[2];
    bool clip = mode == "clip";
    bool camera = mode == "vio" || mode == "lvio" || clip;
    bool radar = mode == "lio" || mode == "lvio" || clip;
    if (!camera && !radar && mode != "imu")
        return 2;
    std::vector<std::string> ids{"imu0"};
    if (camera)
        ids.push_back("cam0");
    if (radar)
        ids.push_back("lidar0");
    int ni = 0, nc = 0, nl = 0;
    ns last = std::numeric_limits<ns>::min();
    reader.scan(ids, [&](const Record &r) {
        if (r.t < last)
            throw std::runtime_error("out of order");
        last = r.t;
        const auto &id = r.channel().id;
        if (id == "imu0") {
            auto m = r.imu();
            if (m.t != r.t || m.accel[2] != 9.81)
                throw std::runtime_error("imu values");
            ++ni;
        } else if (id == "cam0") {
#if SBIN_HAS_IMAGES
            auto im = r.image();
            if (im.width != 32 || im.height != 24 || im.stride < 32)
                throw std::runtime_error("image");
            ++nc;
#else
throw std::runtime_error("no images");
#endif
        } else if (id == "lidar0") {
#if SBIN_HAS_CLOUD
            auto pc = r.cloud();
            if (pc.point(2) != pc.points.data() + 52)
                throw std::runtime_error("point padding");
            ++nl;
#else
throw std::runtime_error("no clouds");
#endif
        } else
            throw std::runtime_error("unselected channel");
        return true;
    });
    if (clip && reader.atOrdinal("imu0", 100).row != 0)
        return 1;
    std::cout << mode << " imu=" << ni << " images=" << nc << " clouds=" << nl << '\n';
    return (ni == (clip ? 97 : 397) && nc == (camera ? (clip ? 10 : 40) : 0) &&
            nl == (radar ? (clip ? 5 : 20) : 0))
               ? 0
               : 1;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
