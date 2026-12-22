#include <slambin/pcl.hpp>
#include "../examples/entry.hpp"
#include <iostream>
using namespace slambin;
static int run(int argc, char **argv) try {
    if (argc != 2)
        return 2;
    Reader db(std::filesystem::u8path(argv[1]));
    auto a = db.at("lidar0", 0), b = db.at("lidar1", 0);
    auto raw = toPcl(a);
    auto xyzi = projectXYZI(a);
    if (raw.cloud.row_step != 52 || raw.cloud.fields.size() != 6 || xyzi.cloud.points.size() != 4 ||
        xyzi.losses.empty())
        return 1;
    auto livox = toPcl(b);
    auto v = CloudFields(b.cloud());
    auto stamp = v.absoluteTime(1, b);
    if (livox.cloud.fields.size() != 7 || !stamp.value ||
        *stamp.value != ns(b.timebase.value() + u64(v.get(1, 0))))
        return 1;
    bool refused = false;
    try {
        projectXYZI(b);
    } catch (...) {
        refused = true;
    }
    if (!refused || projectXYZI(b, "reflectivity").cloud.size() != 3)
        return 1;
    auto data = std::make_shared<std::array<Byte, 9>>(
        std::array<Byte, 9>{0, 0x3f, 0x80, 0, 0, 0x40, 0, 0, 0});
    Json layout = {{"width", 1},         {"height", 1},
                   {"point_step", 9},    {"row_step", 9},
                   {"big_endian", true}, {"fields", Json::array({Json::array({"xy", 1, 7, 2})})}};
    CloudFields be(layout, {std::shared_ptr<const Byte>(data, data->data()), 9});
    auto big = toPcl(Cloud{1, 1, 9, 9, true, layout, be.data}, -5);
    if (!big.cloud.is_bigendian || big.time != -5 || big.cloud.fields.at(0).count != 2 ||
        big.cloud.fields[0].offset != 1 || big.cloud.data.size() != 9 ||
        std::memcmp(big.cloud.data.data(), data->data(), 9))
        return 1;
    if (be.get(0, 0) != 1 || be.get(0, 0, 1) != 2 || be.absoluteTime(0, b).value)
        return 1;
    std::cout << "PCL organized + Livox + unaligned big endian OK";
    return 0;
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
