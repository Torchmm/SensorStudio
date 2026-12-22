#include <chrono>
#include <iostream>
#include <slambin/reader.hpp>
using namespace slambin;
#include "../examples/entry.hpp"
static int run(int argc, char **argv) try {
    if (argc < 2) {
        std::cerr << "Usage: sbin_replay file.sbin [--verify] [imu0 cam0 lidar0 ...]\n";
        return 2;
    }
    Reader reader(std::filesystem::u8path(argv[1]));
    std::vector<std::string> ids;
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--verify") {
            reader.verify();
            std::cout << "Index and CRC checks passed\n";
        } else
            ids.emplace_back(argv[i]);
    }
    for (const auto &ch : reader.channels()) {
        std::cout << ch.id << "  " << ch.count
                  << " records  first codec: " << (ch.count ? reader.at(ch.id, 0).codec() : "empty")
                  << "\n";
    }
    unsigned long long imu = 0, images = 0, clouds = 0, skipped = 0, points = 0;
    double sum_ax = 0;
    auto begin = std::chrono::steady_clock::now();
    reader.scan(ids, [&](const Record &r) {
        switch (r.channel().kind) {
        case Kind::Imu: {
            auto m = r.imu();
            ++imu;
            sum_ax += m.accel[0];
            // Push m.t, m.accel and m.gyro to your estimator.
            break;
        }
#if SBIN_HAS_IMAGES
        case Kind::Image:
        case Kind::Jxl: {
            auto img = r.image();
            ++images;
            // Push r.t and img to the camera queue. Keep img alive when wrapping its pixels.
            break;
        }
#endif
#if SBIN_HAS_CLOUD
        case Kind::Livox:
        case Kind::PointCloud2: {
            auto scan = r.cloud();
            ++clouds;
            points += u64(scan.width) * scan.height;
            // Use scan.layout and r.timebase. Never guess time units or point offsets.
            break;
        }
#endif
        default:
            ++skipped;
        }
        return true;
    });
    const auto elapsed =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    std::cout << "imu=" << imu << " images=" << images << " clouds=" << clouds
              << " points=" << points << " skipped=" << skipped << " sum_ax=" << sum_ax
              << " scan_ms=" << elapsed << "\n";
    return skipped ? 3 : 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
}
