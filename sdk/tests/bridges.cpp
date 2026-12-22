#include <slambin/eigen.hpp>
#include <slambin/opencv.hpp>
#include "../examples/entry.hpp"
using namespace slambin;
static int run(int argc, char **argv) {
    if (argc != 2)
        return 2;
    auto m = Reader(std::filesystem::u8path(argv[1])).at("imu0", 0);
    auto a = toEigen(m);
    if (a.t != m.t || a.accel.z() != 9.81 || a.gyro.y() != m.imu().gyro[1])
        return 1;
    auto p = std::make_shared<std::array<Byte, 8>>();
    (*p)[5] = 33;
    CvImage view({2, 2, 4, "mono8", {std::shared_ptr<const Byte>(p, p->data()), 8}});
    p.reset();
    auto copy = view.copy();
    copy.at<Byte>(1, 1) = 2;
    return view.view().isContinuous() || view.view().at<Byte>(1, 1) != 33;
}
