#include <slambin/estimators.hpp>
#include "entry.hpp"
#include <iostream>
using namespace slambin;
struct InertialInput {
    u64 inertial = 0, images = 0, scans = 0, points = 0;
    std::optional<ns> until;
    bool inputIMU(const Record &r, const Imu &sample) {
        if (sample.t != r.t)
            throw std::logic_error("timestamp");
        ++inertial;
        until = r.t;
        return true;
    }
};
struct VinsInput : InertialInput {
    bool inputImage(unsigned camera, const Record &r, const Image &image) {
        if (!until || *until < r.t || !image.pixels.size || camera > 1)
            throw std::logic_error("image coverage");
        ++images;
        return true;
    }
};
template <class Base> struct LidarInput : Base {
    bool inputScan(const Record &r, const Cloud &cloud, std::optional<ScanWindow> range) {
        if (!this->until || *this->until < r.t || !range || *this->until < range->last)
            throw std::logic_error("scan coverage");
        ++this->scans;
        this->points += u64(cloud.width) * cloud.height;
        return true;
    }
};
template <Pipeline mode, class Target> int runInput(Reader &db, const Roles &roles) {
    Target target;
    auto result = deliver<mode>(db, roles, target, {4, 8});
    std::cout << Json{{"imu", target.inertial},
                      {"camera", target.images},
                      {"lidar", target.scans},
                      {"points", target.points},
                      {"missing_before", result.missingBefore},
                      {"awaiting_imu", result.awaitingImu},
                      {"read", result.playback.delivered}}
                     .dump()
              << std::endl;
    return !target.inertial || (mode != Pipeline::FastLio && !target.images) ||
           (mode != Pipeline::VinsFusion && !target.scans);
}
static int run(int argc, char **argv) try {
    if (argc < 3 || argc > 7)
        throw std::invalid_argument(
            "sbin_fusion FILE vins|fastlio|palvio [imu camera lidar camera2]");
    Reader db(std::filesystem::u8path(argv[1]));
    Roles roles{argc > 3 ? argv[3] : "imu0",
                {{argc > 4 ? argv[4] : "cam0", 0}},
                argc > 5 ? argv[5] : "lidar1",
                true};
    if (argc > 6)
        roles.cameras[argv[6]] = 1;
    std::string mode = argv[2];
    if (mode == "vins")
        return runInput<Pipeline::VinsFusion, VinsInput>(db, roles);
    if (mode == "fastlio")
        return runInput<Pipeline::FastLio, LidarInput<InertialInput>>(db, roles);
    if (mode == "palvio")
        return runInput<Pipeline::PaLvio, LidarInput<VinsInput>>(db, roles);
    throw std::invalid_argument("unknown mode");
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
