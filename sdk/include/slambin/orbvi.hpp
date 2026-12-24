#pragma once
#include "reader.hpp"
#include <stdexcept>

namespace slambin::orbvi {
inline constexpr char messageType[] = "orbvi_usb_msgs/msg/ImageGroup";
using Cameras = std::array<std::string, 4>;
inline const Cameras defaultCameras{"cam0", "cam1", "cam2", "cam3"};

// Both planes retain the mapped data. Padding belongs to the corresponding plane.
struct Planes {
    Image y;
    unsigned strideUV;
    Bytes uv;
};

inline Planes planes(Bytes bytes, const Json &layout) {
    auto field = [&](const char *key) {
        const auto &value = layout.at(key);
        if (!value.is_number_unsigned() || value.get<u64>() > UINT32_MAX)
            throw std::runtime_error("ORBVI: invalid NV12 dimension");
        return value.get<unsigned>();
    };
    unsigned width = field("width"), height = field("height");
    unsigned y = field("stride_y"), uv = field("stride_uv");
    u64 offset = u64(y) * height;
    if (layout.at("codec") != "nv12" || layout.at("encoding") != "nv12" ||
        !width || !height || (width % 2) || (height % 2) || y < width || uv < width ||
        !bytes.data() || offset > bytes.size || u64(uv) * (height / 2) != bytes.size - offset)
        throw std::runtime_error("ORBVI: invalid NV12 layout or byte count");
    return {{width, height, y, "mono8", {bytes.owner, size_t(offset)}}, uv,
            {std::shared_ptr<const Byte>(bytes.owner, bytes.data() + offset),
             bytes.size - size_t(offset)}};
}
inline Planes planes(const Record &frame) {
    return planes(frame.stored(), frame.layout());
}

// After explicitly lossy export, the original frame metadata is still accessible.
inline Json sourceLayout(const Json &layout) {
    return layout.value("codec", "") == "jxl" ? layout.at("original_layout") : layout;
}

struct Group {
    Json metadata;
    std::array<Record, 4> frames;
};

// Match by preserved ordinal, never by nearest time. Missing or mismatched
// cameras fail, including partial clips and mixed source sessions.
inline Group atOrdinal(const Reader &db, u64 ordinal, const Cameras &ids = defaultCameras) {
    Group group{{}, {db.atOrdinal(ids[0], ordinal), db.atOrdinal(ids[1], ordinal),
                     db.atOrdinal(ids[2], ordinal), db.atOrdinal(ids[3], ordinal)}};
    const auto &first = group.frames.front();
    const auto &origin = first.channel().meta;
    for (unsigned i = 0; i < 4; ++i) {
        auto &r = group.frames[i];
        const auto &meta = r.channel().meta;
        auto layout = sourceLayout(r.layout());
        if (!i)
            group.metadata = layout.at("orbvi");
        if (meta.at("source_type") != messageType || meta.at("camera_id") != i ||
            layout.at("camera_id") != i || layout.at("orbvi") != group.metadata ||
            meta.at("source_topic") != origin.at("source_topic") ||
            meta.at("clock_id") != origin.at("clock_id") ||
            meta.at("time_source") != origin.at("time_source") || !r.header_ns ||
            r.t != first.t || r.header_ns != first.header_ns || r.record_ns != first.record_ns)
            throw std::runtime_error("ORBVI: inconsistent image group");
    }
    return group;
}

inline void scan(const Reader &db, const std::function<bool(const Group &)> &visit,
                 const Cameras &ids = defaultCameras, const std::string &imuId = {},
                 const std::function<bool(const Imu &)> &onImu = {}) {
    if (!visit || (!imuId.empty() != bool(onImu)))
        throw std::invalid_argument("ORBVI: provide both IMU channel and callback, or neither");
    std::optional<u64> count;
    for (auto &id : ids) {
        const Channel *channel = nullptr;
        for (auto &ch : db.channels())
            if (ch.id == id)
                channel = &ch;
        if (!channel || (count && channel->count != *count))
            throw std::runtime_error("ORBVI: missing camera or unequal group counts");
        count = channel->count;
    }
    std::vector<std::string> streams{ids[0]};
    if (onImu) {
        bool found = false;
        for (const auto &ch : db.channels())
            if (ch.id == imuId && ch.kind == Kind::Imu)
                found = true;
        if (!found)
            throw std::invalid_argument("ORBVI: missing IMU channel");
        streams.push_back(imuId);
    }
    // Reader::scan enforces compatible clock domains and stable time order.
    db.scan(streams, [&](const Record &r) {
        if (r.channel().id == imuId)
            return onImu(r.imu());
        return visit(atOrdinal(db, r.ordinal, ids));
    });
}
} // namespace slambin::orbvi
