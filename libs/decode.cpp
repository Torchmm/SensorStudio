#include "source.hpp"
#include "wire.hpp"
#include <cstring>
#include <iomanip>
#include <sstream>
namespace studio {
namespace {
using detail::Wire;
void put(Buffer &b, u64 v, unsigned n) {
    for (unsigned j = 0; j < n; j++)
        b.push_back(Byte(v >> (j * 8)));
}
constexpr unsigned sizes[] = {0, 1, 1, 2, 2, 4, 4, 4, 8};
Json value(const Byte *p, unsigned type, bool big = false) {
    unsigned n = sizes[type];
    u64 v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= u64(p[big ? n - i - 1 : i]) << (8 * i);
    switch (type) {
    case 1:
        return int8_t(v);
    case 3:
        return int16_t(v);
    case 5:
        return int32_t(v);
    case 7: {
        float f;
        auto bits = unsigned(v);
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 8: {
        double d;
        std::memcpy(&d, &v, 8);
        return d;
    }
    default:
        return v;
    }
}
void pointcloud(Frame &f, Wire &w, const Json &cfg) {
    auto &a = f.layout;
    auto height = w.get(), width = w.get(), n = w.get();
    require(n <= 4096, "PointCloud2 field count");
    Json fields = Json::array();
    std::set<string> names;
    for (unsigned i = 0; i < n; i++) {
        auto name = w.text();
        auto off = w.get(), type = w.get(1), count = w.get();
        require(type && type <= 8 && count && names.insert(name).second,
                "PointCloud2 field type/count/name");
        fields.push_back({name, off, type, count});
    }
    bool be = w.get(1) != 0;
    auto stride = w.get(), line = w.get();
    f.data = w.blob();
    require(stride && width * stride <= line && line * height == f.data.size(),
            "PointCloud2 row_step or data length");
    Json signature = Json::array();
    static const char *tags[] = {"", "i8", "u8", "i16", "u16", "i32", "u32", "f32", "f64"};
    for (auto &field : fields) {
        auto type = field[2].get<unsigned>();
        require(field[1].get<u64>() + sizes[type] * field[3].get<u64>() <= stride,
                "PointCloud2 field span");
        signature.push_back({field[0], tags[type], field[1], field[3]});
    }
    a.update(Json{{"width", width},
                  {"height", height},
                  {"fields", fields},
                  {"big_endian", be},
                  {"point_step", stride},
                  {"row_step", line},
                  {"is_dense", bool(w.get(1))}});
    if (cfg.contains("layout")) {
        auto &l = cfg.at("layout");
        valid(l.at("point_step") == stride && l.at("fields") == signature &&
                  l.value("big_endian", be) == be,
              "PointCloud2 布局变化，需重新确认");
    }
    if (cfg.contains("semantic"))
        for (auto &it : cfg.at("semantic").items())
            valid(names.count(it.key()), "unknown cloud field " + it.key());
    if (cfg.contains("point_time")) {
        auto &t = cfg.at("point_time");
        string unit = t.at("unit"), base = t.at("base"), name = t.at("field");
        valid(names.count(name) && (unit == "ns" || unit == "us" || unit == "ms" || unit == "s") &&
                  ((t.at("kind") == "relative" && (base == "header" || base == "record")) ||
                   (t.at("kind") == "absolute" && base == "absolute")),
              "逐点时间字段、单位或基准无效");
        a["point_time"] = {name, unit, base};
    }
}
} // namespace
// Header.stamp ends at byte 12 for both ROS1 and encapsulated ROS2.
ns rosTime(Source &s, const Topic &t, u64 row, bool base, unsigned *payloadBytes) try {
    size_t total = 0;
    auto bytes = s.read(t, row, base ? (1u << 20) + 32u : payloadBytes ? 512u : 12u, &total);
    if (payloadBytes)
        *payloadBytes = detail::payloadLength(t.type, t.encoding == "cdr", bytes.data(),
                                              bytes.size(), total);
    Wire wire(bytes, t.encoding == "cdr");
    if (!wire.cdr)
        wire.get();
    ns stamp = wire.headerStamp();
    if (!base)
        return stamp;
    valid(t.kind == Kind::Livox, "timebase requires Livox");
    wire.text();
    auto tick = wire.get(8);
    require(tick <= INT64_MAX, "invalid Livox timebase");
    return ns(tick);
} catch (Error &e) {
    e.topic = t.name;
    e.ordinal = to_string(row);
    throw;
}
Frame decode(Source &s, const Topic &t, u64 row, const Json &cfg) try {
    require(t.reason.empty(), t.reason);
    checkpoint(s.cancel);
    if (t.encoding == "file")
        return readFileFrame(s, t, row);
    if (s.sbin) {
        auto r = s.sbin->at(t.name, row);
        Frame f;
        f.layout = r.layout();
        f.header = r.header_ns;
        f.base = r.timebase;
        f.time = r.t;
        Bytes data;
        if (t.kind == Kind::PointCloud2 || t.kind == Kind::Livox)
            data = r.cloud().points;
        else
            data = r.stored();
        f.data.assign(data.data(), data.data() + data.size);
        return f;
    }
    if (t.orbvi) {
        auto f = readOrbvi(s, t, row);
        auto time = cfg.value("time_source", "header");
        valid(time == "record" || time == "header", "ORBVI time source");
        f.time = time == "record" ? t.rows[row].record : f.header.value();
        if (cfg.contains("image_layout"))
            for (auto &r : cfg.at("image_layout").items())
                valid(f.layout.contains(r.key()) && f.layout.at(r.key()) == r.value(),
                      "ORBVI image layout changed: " + r.key());
        return f;
    }
    auto bytes = s.read(t, row);
    Wire w(bytes, t.encoding == "cdr");
    Frame f;
    auto &a = f.layout;
    if (!w.cdr)
        a["ros_seq"] = to_string(w.get());
    f.header = w.headerStamp();
    a["frame_id"] = w.text();
    if (t.kind == Kind::Imu) {
        a["accel_unit"] = "m/s^2";
        a["gyro_unit"] = "rad/s";
        a["orientation_xyzw"] = w.doubles(4);
        a["orientation_covariance"] = w.doubles(9);
        u64 gyro[3];
        for (auto &v : gyro)
            v = w.get(8);
        a["angular_velocity_covariance"] = w.doubles(9);
        for (int i = 0; i < 3; i++)
            put(f.data, w.get(8), 8);
        for (auto v : gyro)
            put(f.data, v, 8);
        a["linear_acceleration_covariance"] = w.doubles(9);
    } else if (t.kind == Kind::Image) {
        if (t.type == "sensor_msgs/msg/Image") {
            auto h = w.get(), width = w.get();
            auto enc = w.text();
            bool be = w.get(1) != 0;
            auto step = w.get();
            f.data = w.blob();
            unsigned n = enc == "mono8" || enc == "8UC1"     ? 1
                         : enc == "mono16" || enc == "16UC1" ? 2
                         : enc == "rgb8" || enc == "bgr8"    ? 3
                         : enc.rfind("bayer_", 0) == 0 ? (enc.find("16") != string::npos ? 2 : 1)
                                                       : 0;
            require(n && width && h && step >= n * width && step * h == f.data.size(),
                    "Image encoding/step/data length");
            a.update(Json{{"codec", "raw"},
                          {"height", h},
                          {"width", width},
                          {"step", step},
                          {"encoding", enc},
                          {"big_endian", be}});
        } else {
            auto format = w.text();
            a["format"] = format;
            f.data = w.blob();
            require(format.find("compressedDepth") == string::npos && f.data.size() >= 8,
                    "unsupported compressed image");
            if (!memcmp(f.data.data(), "\xff\xd8\xff", 3))
                a["codec"] = "jpeg";
            else if (!memcmp(f.data.data(), "\x89PNG\r\n\x1a\n", 8))
                a["codec"] = "png";
            else
                throw Error(4, "decode", "unknown compressed image");
        }
        if (cfg.contains("image_layout")) {
            auto &rules = cfg.at("image_layout");
            valid(rules.is_object(), "image layout must be a map");
            for (auto &r : rules.items()) {
                auto key = r.key();
                valid(key == "codec" || key == "encoding" || key == "width" || key == "height" ||
                      key == "step" || key == "big_endian", "unknown image layout rule");
                valid(a.contains(key) && a.at(key) == r.value(), "image layout changed: " + key);
            }
        }
    } else if (t.kind == Kind::PointCloud2)
        pointcloud(f, w, cfg);
    else if (t.kind == Kind::Livox) {
        f.base = w.get(8);
        auto n = w.get();
        a["point_num"] = n;
        a["lidar_id"] = w.get(1);
        a["rsvd"] = {w.get(1), w.get(1), w.get(1)};
        a["point_time"] = {"offset_time", "ns", "timebase"};
        if (cfg.contains("point_time")) {
            auto &p = cfg.at("point_time");
            valid(p.at("field") == "offset_time" && p.at("unit") == "ns" &&
                      p.at("kind") == "relative" && p.at("base") == "timebase" &&
                      p.value("base_unit", "ns") == "ns",
                  "Livox point_time");
        }
        require(w.get() == n && n <= bytes.size() / 19, "Livox point_num mismatch");
        // The ROS 1 layout is already the 19-byte little-endian SDK layout.
        // CDR inserts one byte between points and may require endian conversion.
        if (!w.big) {
            const size_t step = w.cdr ? 20 : 19;
            const size_t size = size_t(n) * 19;
            auto points = w.take(n ? size_t(n - 1) * step + 19 : 0);
            if (*f.base > u64(INT64_MAX) - UINT32_MAX)
                for (size_t i = 0; i < n; ++i) {
                    auto p = points + step * i;
                    u64 d = p[0] | (u64(p[1]) << 8) | (u64(p[2]) << 16) | (u64(p[3]) << 24);
                    require(*f.base <= u64(INT64_MAX) - d, "Livox point time overflow");
                }
            if (!w.cdr)
                f.data.assign(points, points + size);
            else {
                f.data.resize(size);
                for (size_t i = 0; i < n; ++i)
                    std::memcpy(f.data.data() + 19 * i, points + step * i, 19);
            }
        } else {
            f.data.reserve(size_t(n) * 19);
            for (u64 i = 0; i < n; i++) {
                auto d = w.get();
                require(*f.base <= INT64_MAX - d, "Livox point time overflow");
                put(f.data, d, 4);
                for (int j = 0; j < 3; j++)
                    put(f.data, w.get(), 4);
                for (int j = 0; j < 3; j++)
                    put(f.data, w.get(1), 1);
            }
        }
    }
    require(w.pos == bytes.size() || (w.cdr && bytes.size() - w.pos <= 3),
            "unexpected message tail");
    auto src = cfg.value("time_source", "header");
    valid(src == "header" || src == "record" ||
              (src == "timebase" && f.base && *f.base <= INT64_MAX),
          "时间来源不可用");
    f.time = src == "record" ? t.rows.at(row).record : src == "header" ? *f.header : ns(*f.base);
    if (t.kind == Kind::Imu) {
        Buffer b;
        put(b, f.time, 8);
        b.insert(b.end(), f.data.begin(), f.data.end());
        f.data.swap(b);
    }
    return f;
} catch (Error &e) {
    e.topic = t.name;
    e.ordinal = to_string(row);
    throw;
}
Json preview(Source &s, const Topic &t, u64 row) {
    valid(row < t.rows.size(), "ordinal out of range");
    auto &r = t.rows[row];
    Json j = {
        {"topic", t.name},     {"ordinal", to_string(row)}, {"record_ns", to_string(r.record)},
        {"type", t.original},  {"volume", r.volume},        {"offset", to_string(r.offset)},
        {"sources", t.sources}};
    if (!t.reason.empty()) {
        auto data = s.read(t, row);
        std::ostringstream str;
        str << std::hex << std::setfill('0');
        for (size_t i = 0; i < std::min<size_t>(64, data.size()); i++)
            str << std::setw(2) << int(data[i]);
        j["hex"] = str.str();
        j["reason"] = t.reason;
        return j;
    }
    auto f = decode(s, t, row, Json::object());
    auto &a = f.layout;
    if (t.orbvi) {
        j["source_topic"] = t.groupTopic;
        j["camera_id"] = t.camera;
    }
    j["layout"] = a;
    j["header_ns"] = f.header ? Json(to_string(*f.header)) : Json(nullptr);
    j["selected_ns"] = f.timed ? Json(to_string(f.time)) : Json(nullptr);
    if (t.encoding == "file")
        j["record_ns"] = nullptr;
    if (s.sbin) {
        auto rec = s.sbin->at(t.name, row);
        j["ordinal"] = to_string(rec.ordinal);
        if (!rec.record_ns)
            j["record_ns"] = nullptr;
    }
    j["bytes"] = to_string(f.data.size());
    if (f.base)
        j["timebase"] = to_string(*f.base);
    if (t.kind == Kind::Imu) {
        int pos = 8;
        for (auto key : {"ax", "ay", "az", "gx", "gy", "gz"}) {
            j[key] = value(f.data.data() + pos, 8);
            pos += 8;
        }
    } else if (t.kind == Kind::PointCloud2) {
        auto width = a["width"].get<u64>(), height = a["height"].get<u64>();
        for (u64 i = 0; i < std::min<u64>(width * height, 8); i++) {
            auto p = f.data.data() + i / width * a["row_step"].get<u64>() +
                     i % width * a["point_step"].get<u64>();
            Json pt = Json::object();
            for (auto &field : a["fields"]) {
                auto type = field[2].get<unsigned>(), cnt = field[3].get<unsigned>();
                auto &dst = pt[field[0].get<string>()];
                for (unsigned k = 0; k < std::min(cnt, 32u); k++) {
                    auto v = value(p + field[1].get<unsigned>() + k * sizes[type], type,
                                   a["big_endian"]);
                    if (cnt == 1)
                        dst = v;
                    else
                        dst.push_back(v);
                }
            }
            j["points"].push_back(pt);
        }
    } else if (t.kind == Kind::Livox) {
        for (size_t i = 0; i < std::min<size_t>(8, f.data.size() / 19); i++) {
            auto p = f.data.data() + 19 * i;
            j["points"].push_back({{"offset_time", value(p, 6)},
                                   {"x", value(p + 4, 7)},
                                   {"y", value(p + 8, 7)},
                                   {"z", value(p + 12, 7)},
                                   {"reflectivity", p[16]},
                                   {"tag", p[17]},
                                   {"line", p[18]}});
        }
    }
    return j;
}
} // namespace studio
