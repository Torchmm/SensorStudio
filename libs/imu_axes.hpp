#pragma once
#include "source.hpp"

namespace studio {
inline bool hasFluAxes(const Source &s, const string &name) {
    if (s.sbin)
        for (const auto &c : s.sbin->channels())
            if (c.id == name)
                return c.meta.contains("imu_frame") && c.meta.at("imu_frame") == "FLU";
    return false;
}

inline void markFluAxes(Json &meta) {
    valid(!meta.contains("imu_frame") || meta.at("imu_frame") == "FRD",
          "仅支持前右下 IMU，不能对已转换的前左上通道再次换轴");
    meta["imu_frame"] = "FLU";
    meta["imu_transform"] = {{"from", "FRD"}, {"to", "FLU"}, {"axis_signs", {1, -1, -1}},
                             {"world_frame", "unchanged"}};
}

// Little-endian <q6d. Rotate 180 degrees around +X by flipping exactly four
// IEEE 754 sign bits, preserving timestamps, precision and NaN payloads.
inline void rotateImuFrdToFlu(Buffer &data) {
    require(data.size() == 56, "IMU length");
    for (auto component : {1, 2, 4, 5})
        data[8 + component * 8 + 7] ^= 0x80;
}

inline void rotateImuLayout(Json &layout) {
    // Body axes change, world axes stay fixed. Unavailable ROS fields are
    // retained verbatim, including the -1 covariance sentinel and zero quaternion.
    bool orientation = true;
    for (auto key : {"orientation_covariance", "linear_acceleration_covariance",
                     "angular_velocity_covariance"}) {
        if (!layout.contains(key))
            continue;
        auto &cov = layout.at(key);
        require(cov.is_array() && cov.size() == 9, "IMU covariance layout");
        if (cov[0] == -1) {
            if (string(key) == "orientation_covariance")
                orientation = false;
            continue;
        }
        // R C R^T with R = diag(1,-1,-1).
        for (auto i : {1, 2, 3, 6})
            cov[i] = -cov[i].get<double>();
    }
    if (orientation && layout.contains("orientation_xyzw")) {
        auto &q = layout.at("orientation_xyzw");
        require(q.is_array() && q.size() == 4, "IMU orientation layout");
        if (q[0] != 0 || q[1] != 0 || q[2] != 0 || q[3] != 0) {
            // q_world_flu = q_world_frd * (1, 0, 0, 0) in xyzw order.
            Json rotated = {q[3], q[2], -q[1].get<double>(), -q[0].get<double>()};
            q = std::move(rotated);
        }
    }
    if (layout.contains("frame_id") && layout.at("frame_id").is_string()) {
        auto id = layout.at("frame_id").get<string>();
        if (!id.empty()) {
            layout["source_frame_id"] = id;
            layout["frame_id"] = id + "_flu";
        }
    }
}
} // namespace studio
