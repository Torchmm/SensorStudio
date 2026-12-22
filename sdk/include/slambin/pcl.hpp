#pragma once
#include "fields.hpp"
#include <pcl/point_cloud.h>
#include <pcl/point_types.h>
#include <pcl/PCLPointCloud2.h>
namespace slambin {
struct PclFrame {
    pcl::PCLPointCloud2 cloud;
    Json layout;
    ns time;
    std::optional<u64> timebase;
};
inline PclFrame toPcl(const Cloud &x, ns time, std::optional<u64> base = {}) {
    CloudFields view(x);
    if (view.width != x.width || view.height != x.height || view.line != x.row_step ||
        view.stride != x.point_step || view.big != x.big_endian)
        throw std::invalid_argument("PCL layout mismatch");
    PclFrame out{{}, x.layout, time, base};
    auto &c = out.cloud;
    c.width = x.width;
    c.height = x.height;
    c.point_step = x.point_step;
    c.row_step = x.row_step;
    c.is_bigendian = x.big_endian;
    c.is_dense = x.layout.value("is_dense", false);
    if (x.points.size)
        c.data.assign(x.points.data(), x.points.data() + x.points.size);
    auto field = [&](std::string name, unsigned offset, unsigned type, unsigned count = 1) {
        pcl::PCLPointField f;
        f.name = std::move(name);
        f.offset = offset;
        f.datatype = type;
        f.count = count;
        c.fields.push_back(f);
    };
    for (const auto &f : view.fields)
        field(f.name, f.offset, f.type, f.count);
    return out;
}
inline PclFrame toPcl(const Record &r) { return toPcl(r.cloud(), r.t, r.timebase); }
struct PclXYZI {
    pcl::PointCloud<pcl::PointXYZI> cloud;
    std::vector<std::string> losses;
    ns time;
    Json layout;
    std::optional<u64> timebase;
};
inline PclXYZI projectXYZI(const Record &r, const std::string &intensity = "intensity") {
    auto cloud = r.cloud();
    CloudFields view(cloud);
    PclXYZI out;
    out.time = r.t;
    out.layout = cloud.layout;
    out.timebase = r.timebase;
    auto ids = view.xyzi(intensity, out.losses);
    auto &c = out.cloud;
    c.width = cloud.width;
    c.height = cloud.height;
    c.is_dense = true;
    c.points.resize(u64(c.width) * c.height);
    for (u64 i = 0; i < c.points.size(); i++) {
        auto &p = c.points[i];
        p.x = view.asFloat(i, ids[0]);
        p.y = view.asFloat(i, ids[1]);
        p.z = view.asFloat(i, ids[2]);
        p.intensity = view.asFloat(i, ids[3]);
        c.is_dense &= std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                      std::isfinite(p.intensity);
    }
    return out;
}
} // namespace slambin
