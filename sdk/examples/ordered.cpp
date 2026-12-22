#include <slambin/replay.hpp>
#include <iostream>
using namespace slambin;
#include "entry.hpp"
static int run(int argc, char **argv) try {
    if (argc < 3) {
        std::cerr << "sbin_ordered file.sbin workers [imu0 cam0 lidar0 ...]\n";
        return 2;
    }
    Reader reader(std::filesystem::u8path(argv[1]));
    int workers = std::stoi(argv[2]);
    if (workers < 1 || workers > 32)
        throw std::runtime_error("expected 1..32 workers");
    std::vector<std::string> ids(argv + 3, argv + argc);

    u64 imu = 0, images = 0, clouds = 0;
    AlgorithmInput input;
    input.imu = [&](auto &, auto &) {
        ++imu;
        return true;
    };
    input.camera = [&](auto &, auto &) {
        ++images;
        return true;
    };
    input.lidar = [&](auto &, auto &) {
        ++clouds;
        return true;
    };
    auto report = replay(reader.query(ids), {unsigned(workers), unsigned(workers) * 3}, input);
    std::cout << "workers=" << workers << " imu=" << imu << " images=" << images
              << " clouds=" << clouds << " ms=" << report.ms
              << " peak_reserved=" << report.peakBytes << " stored=" << reader.stats().storedBytes
              << std::endl;
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
}
