#pragma once
#include "reader.hpp"
#include <Eigen/Core>
namespace slambin {
struct EigenImu {
    ns t;
    Eigen::Vector3d accel, gyro;
    Json layout;
};
inline EigenImu toEigen(const Record &r) {
    auto m = r.imu();
    return {m.t, Eigen::Map<const Eigen::Vector3d>(m.accel.data()),
            Eigen::Map<const Eigen::Vector3d>(m.gyro.data()), r.layout()};
}
} // namespace slambin
