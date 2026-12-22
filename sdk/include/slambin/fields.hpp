#pragma once
#include "reader.hpp"
#include <cmath>
#include <algorithm>
#include <stdexcept>
#include <cstring>
namespace slambin {
struct PointTime {
    std::optional<ns> value;
    std::string reason;
};
struct CloudFields {
    using string = std::string;
    static void require(bool ok, const char *msg) {
        if (!ok)
            throw std::runtime_error(msg);
    }
    struct Field {
        string name;
        unsigned offset, type, count, bytes;
    };
    Bytes data;
    Json time;
    u64 width, height, stride, line;
    bool big = false;
    std::vector<Field> fields;
    explicit CloudFields(const Cloud &x) : CloudFields(x.layout, x.points) {}
    CloudFields(const Json &a, Bytes bytes)
        : data(std::move(bytes)), time(a.value("point_time", Json())) {
        if (a.contains("point_num")) {
            width = a.at("point_num");
            height = 1;
            stride = 19;
            line = 19 * width;
            fields = {{"offset_time", 0, 6, 1, 4},
                      {"x", 4, 7, 1, 4},
                      {"y", 8, 7, 1, 4},
                      {"z", 12, 7, 1, 4},
                      {"reflectivity", 16, 2, 1, 1},
                      {"tag", 17, 2, 1, 1},
                      {"line", 18, 2, 1, 1}};
        } else {
            width = a.at("width");
            height = a.at("height");
            stride = a.at("point_step");
            line = a.at("row_step");
            big = a.at("big_endian");
            for (auto &item : a.at("fields")) {
                unsigned t = item[2], n = t <= 2 ? 1 : t <= 4 ? 2 : t <= 7 ? 4 : 8;
                require(t > 0 && t <= 8, "unsupported point type");
                fields.push_back({item[0], item[1], t, item[3], n});
            }
        }
        require((!data.size || data.data()) && width <= UINT32_MAX && height <= UINT32_MAX &&
                    stride <= UINT32_MAX && line <= UINT32_MAX && stride &&
                    width <= line / stride && (!line || height <= data.size / line) &&
                    line * height == data.size,
                "cloud bounds");
        for (auto &v : fields)
            require(v.count && v.offset <= stride && v.count <= (stride - v.offset) / v.bytes,
                    "field span");
    }
    int index(const string &name) const {
        for (size_t i = 0; i < fields.size(); i++)
            if (fields[i].name == name)
                return int(i);
        return -1;
    }
    double get(u64 i, int k, unsigned sub = 0) const {
        if (k < 0)
            return std::numeric_limits<double>::quiet_NaN();
        auto &v = fields.at(k);
        require(i < width * height && sub < v.count, "point bounds");
        auto p = data.data() + i / width * line + i % width * stride + v.offset + sub * v.bytes;
        u64 bits = 0;
        for (unsigned j = 0; j < v.bytes; j++)
            bits |= u64(p[big ? v.bytes - 1 - j : j]) << (j * 8);
        switch (v.type) {
        case 1:
            return int8_t(bits);
        case 3:
            return int16_t(bits);
        case 5:
            return int32_t(bits);
        case 7: {
            float x;
            uint32_t b = uint32_t(bits);
            memcpy(&x, &b, 4);
            return x;
        }
        case 8: {
            double x;
            memcpy(&x, &bits, 8);
            return x;
        }
        default:
            return double(bits);
        }
    }
    PointTime absoluteTime(u64 i, std::optional<ns> header, std::optional<ns> record,
                           std::optional<u64> base) const {
        if (!time.is_array() || time.size() != 3)
            return {{}, "point time semantics unavailable"};
        int k = index(time.at(0));
        if (k < 0 || fields[k].count != 1)
            return {{}, "missing scalar time field"};
        auto unit = time.at(1);
        auto basis = time.at(2);
        double factor = unit == "ns"   ? 1
                        : unit == "us" ? 1e3
                        : unit == "ms" ? 1e6
                        : unit == "s"  ? 1e9
                                       : 0;
        if (!factor)
            return {{}, "unknown point time unit"};
        double raw = std::round(get(i, k) * factor);
        if (!std::isfinite(raw) || raw < -0x1p63 || raw >= 0x1p63)
            return {{}, "point time overflow"};
        std::optional<ns> origin;
        if (basis == "absolute")
            origin = 0;
        if (basis == "header")
            origin = header;
        if (basis == "record")
            origin = record;
        if (basis == "timebase" && base && *base <= INT64_MAX)
            origin = ns(*base);
        if (!origin)
            return {{}, "missing or invalid point time base"};
        ns delta = ns(raw);
        if ((delta > 0 && *origin > INT64_MAX - delta) ||
            (delta < 0 && *origin < INT64_MIN - delta))
            return {{}, "absolute point time overflow"};
        return {*origin + delta, {}};
    }
    PointTime absoluteTime(u64 i, const Record &r) const {
        return absoluteTime(i, r.header_ns, r.record_ns, r.timebase);
    }
    std::array<int, 4> xyzi(const string &intensity, std::vector<string> &losses) const {
        require(intensity == "intensity" || intensity == "reflectivity",
                "choose intensity or explicitly map reflectivity");
        std::array<int, 4> ids = {index("x"), index("y"), index("z"), index(intensity)};
        for (auto k : ids)
            require(k >= 0 && fields[k].count == 1, "missing scalar XYZI field");
        for (size_t k = 0; k < fields.size(); k++) {
            if (std::find(ids.begin(), ids.end(), int(k)) == ids.end())
                losses.push_back("omit " + fields[k].name);
            else if (fields[k].type != 7)
                losses.push_back(fields[k].name + " to float32");
        }
        if (intensity == "reflectivity")
            losses.push_back("reflectivity explicitly projected as intensity");
        return ids;
    }
    float asFloat(u64 i, int k) const {
        double x = get(i, k);
        require(!std::isfinite(x) || std::abs(x) <= std::numeric_limits<float>::max(),
                "float32 overflow");
        return static_cast<float>(x);
    }
};
} // namespace slambin
