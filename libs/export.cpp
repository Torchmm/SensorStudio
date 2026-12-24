#include "export.hpp"
#include "imu_axes.hpp"
#include "points.hpp"
#include <algorithm>
#include <numeric>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <random>
#include <png.h>
#include <jpeglib.h>
#include <csetjmp>
namespace studio {
namespace {
struct JpegState {
    struct Handler {
        jpeg_error_mgr base{};
        std::jmp_buf jump;
    } handler;
    jpeg_compress_struct c{};
    unsigned char *result = nullptr;
    unsigned long size = 0;
    ~JpegState() {
        jpeg_destroy_compress(&c);
        std::free(result);
    }
};
Buffer jpeg(const Image &im, int quality) {
    valid(im.encoding == "mono8" || im.encoding == "rgb8" || im.encoding == "bgr8",
          "JPEG requires mono8 or RGB8");
    auto state = std::make_unique<JpegState>();
    auto &c = state->c;
    c.err = jpeg_std_error(&state->handler.base);
    c.err->error_exit = [](j_common_ptr p) {
        std::longjmp(reinterpret_cast<JpegState::Handler *>(p->err)->jump, 1);
    };
    if (setjmp(state->handler.jump))
        throw Error(5, "jpeg", "JPEG compression failed");
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c, &state->result, &state->size);
    c.image_width = im.width;
    c.image_height = im.height;
    c.input_components = im.encoding == "mono8" ? 1 : 3;
    c.in_color_space = c.input_components == 1 ? JCS_GRAYSCALE
                       : im.encoding == "bgr8" ? JCS_EXT_BGR
                                               : JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, quality, TRUE);
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        auto row = const_cast<Byte *>(im.pixels.data() + size_t(c.next_scanline) * im.stride);
        require(jpeg_write_scanlines(&c, &row, 1) == 1, "JPEG scanline");
    }
    jpeg_finish_compress(&c);
    return {state->result, state->result + state->size};
}
Buffer pngData(const Image &im, bool big) {
    bool wide =
        im.encoding == "mono16" || im.encoding == "16UC1" || im.encoding.find("16") != string::npos;
    bool rgb = im.encoding == "rgb8" || im.encoding == "bgr8";
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = im.width;
    png.height = im.height;
    png.format = wide                    ? PNG_FORMAT_LINEAR_Y
                 : !rgb                  ? PNG_FORMAT_GRAY
                 : im.encoding == "bgr8" ? PNG_FORMAT_BGR
                                         : PNG_FORMAT_RGB;
    const auto *pixels = im.pixels.data();
    Buffer tmp;
    unsigned step = im.stride;
    if (wide) {
        tmp.resize(u64(im.width) * im.height * 2);
        step = im.width;
        for (unsigned y = 0; y < im.height; y++)
            for (unsigned x = 0; x < im.width; x++) {
                auto p = pixels + y * im.stride + x * 2;
                auto q = tmp.data() + 2 * (y * step + x);
                q[0] = p[big];
                q[1] = p[!big];
            }
        pixels = tmp.data();
    }
    size_t n = 0;
    require(png_image_write_to_memory(&png, nullptr, &n, 0, pixels, step, nullptr), "PNG size");
    Buffer result(n);
    require(png_image_write_to_memory(&png, result.data(), &n, 0, pixels, step, nullptr),
            "PNG encoding");
    result.resize(n);
    auto restored = decodeImage(borrow(result), Json{{"codec", "png"}});
    require(restored.width == im.width && restored.height == im.height, "PNG dimensions");
    for (unsigned y = 0; y < im.height; y++) {
        auto p = pixels + size_t(y) * step * (wide ? 2 : 1),
             q = restored.pixels.data() + y * restored.stride;
        if (im.encoding == "bgr8") {
            for (unsigned x = 0; x < im.width; x++)
                for (unsigned j = 0; j < 3; j++)
                    require(q[3 * x + j] == p[3 * x + 2 - j], "PNG BGR mismatch");
        } else
            require(!std::memcmp(p, q, restored.stride), "PNG pixel mismatch");
    }
    return result;
}
void cloudData(std::ostream &out, const Frame &f, const string &format, const ExportOptions &opts,
               vector<string> &losses, Cancel stop) {
    PointView v(f);
    if (format == "xyzi") {
        auto ids = v.xyzi(opts.intensity, losses);
        if (v.height > 1)
            losses.push_back("organization in manifest only");
        for (u64 i = 0; i < v.width * v.height; i++) {
            if (!(i % 4096))
                checkpoint(stop);
            Byte block[16];
            for (int j = 0; j < 4; ++j) {
                float x = v.asFloat(i, ids[j]);
                uint32_t u;
                std::memcpy(&u, &x, 4);
                for (int b = 0; b < 4; b++)
                    block[j * 4 + b] = Byte(u >> (8 * b));
            }
            out.write((char *)block, 16);
        }
        return;
    }
    std::set<string> names;
    std::ostringstream fields, sizes, types, counts;
    for (auto &field : v.fields) {
        valid(!field.name.empty() && field.name.find_first_of(" \n\r\t#") == string::npos &&
                  names.insert(field.name).second,
              "invalid or ambiguous PCD field");
        fields << " " << field.name;
        sizes << " " << field.bytes;
        types << " " << (field.type > 6 ? 'F' : field.type % 2 ? 'I' : 'U');
        counts << " " << field.count;
    }
    out << "VERSION 0.7\nFIELDS" << fields.str() << "\nSIZE" << sizes.str() << "\nTYPE"
        << types.str() << "\nCOUNT" << counts.str() << "\nWIDTH " << v.width << "\nHEIGHT "
        << v.height << "\nVIEWPOINT";
    auto pose = f.layout.value("viewpoint", Json::array());
    if (pose.empty())
        out << " 0 0 0 1 0 0 0";
    else {
        valid(pose.size() == 7, "VIEWPOINT length");
        for (auto &val : pose) {
            auto token = val.is_string() ? val.get<string>() : val.dump();
            size_t k;
            auto num = std::stod(token, &k);
            valid(k == token.size() && std::isfinite(num), "VIEWPOINT");
            out << " " << std::setprecision(17) << num;
        }
    }
    out << "\nPOINTS " << v.width * v.height << "\nDATA binary\n";
    for (u64 y = 0; y < v.height; y++) {
        checkpoint(stop);
        for (u64 x = 0; x < v.width; x++)
            for (auto &field : v.fields) {
                auto p = f.data.data() + y * v.line + x * v.stride + field.offset;
                if (!v.big)
                    out.write((const char *)p, field.count * field.bytes);
                else
                    for (unsigned n = 0; n < field.count; n++)
                        for (unsigned j = field.bytes; j; j--)
                            out.put(char(p[n * field.bytes + j - 1]));
            }
    }
}
double axis(const Byte *p) {
    u64 bits = 0;
    for (int j = 0; j < 8; j++)
        bits |= u64(p[j]) << (8 * j);
    double x;
    std::memcpy(&x, &bits, 8);
    return x;
}
} // namespace
Json inspectPoint(const Frame &frame, u64 i, std::optional<ns> record) {
    PointView v(frame);
    valid(i < v.width * v.height, "point index out of range");
    Json fields = Json::object();
    for (unsigned k = 0; k < v.fields.size(); k++) {
        auto &field = v.fields[k];
        Json values = Json::array();
        for (unsigned j = 0; j < field.count; j++) {
            auto x = v.get(i, k, j);
            values.push_back(field.type <= 6    ? Json(ns(x))
                             : std::isfinite(x) ? Json(x)
                                                : Json(std::isnan(x) ? "NaN"
                                                       : x < 0       ? "-Inf"
                                                                     : "+Inf"));
        }
        fields[field.name] = field.count == 1 ? values[0] : values;
    }
    auto time = v.absoluteTime(i, frame.header, record, frame.base);
    return {{"index", i},
            {"fields", fields},
            {"absolute_ns", time.value ? Json(to_string(*time.value)) : Json(nullptr)},
            {"reason", time.reason},
            {"point_time", v.time}};
}
Json extractStream(Source &s, const Topic &t, const Path &out, const string &format,
                   const ExportOptions &opts) {
    valid(!fs::exists(out) && !out.filename().empty(), "target exists or unnamed");
    bool imu = t.kind == Kind::Imu, camera = t.kind == Kind::Image;
    valid(t.reason.empty() && !t.rows.empty(), "disabled or empty channel");
    if (opts.imuFrdToFlu)
        valid(imu && !hasFluAxes(s, t.name), "请选择尚未转换的前右下 IMU 通道");
    valid(imu      ? (format == "imu-bin" || format == "csv" || format == "txt")
          : camera ? (format == "original" || format == "png" || format == "jpeg")
                   : (format == "original" || format == "xyzi" || format == "pcd"),
          "unsupported extraction format");
    valid(format != "jpeg" || (opts.quality >= 1 && opts.quality <= 100 && opts.allowLossy),
          "JPEG requires --allow-lossy --quality 1..100");
    valid(format != "xyzi" || opts.allowLossy, "XYZI requires --allow-lossy");
    valid(opts.order == "source" || opts.order == "time", "unknown order");
    valid(!opts.originalUnits ||
              (imu && format != "imu-bin" && t.encoding == "file" && s.options.contains("units")),
          "source units require an IMU text file and text output");
    auto parent = fs::absolute(out).parent_path();
    fs::create_directories(parent);
    auto dir = parent / (".extract-" + to_string(std::random_device{}()));
    require(fs::create_directory(dir), "temporary directory");
    struct Cleanup {
        Path p;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(p, ec);
        }
    } cleanup{dir};
    std::ofstream file;
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(dir / (imu ? "data" : "manifest.jsonl"), std::ios::binary);
    if (imu && format == "csv")
        file << "timestamp_ns,ax,ay,az,gx,gy,gz\n";
    vector<u64> order(t.rows.size());
    std::iota(order.begin(), order.end(), 0);
    if (opts.row) {
        valid(*opts.row < t.rows.size(), "missing row");
        order = {*opts.row};
    }
    if (opts.order == "time" || !opts.range.is_null()) {
        vector<ns> stamps(t.rows.size());
        for (auto i : order) {
            checkpoint(s.cancel);
            if (s.sbin) {
                stamps[i] = t.selectedTimes.at(i);
                continue;
            }
            auto f = decode(s, t, i, opts.cfg);
            valid(f.timed, "time required");
            stamps[i] = f.time;
        }
        if (!opts.range.is_null()) {
            ns origin = opts.range.contains("origin_ns")
                            ? integer(opts.range.at("origin_ns"))
                            : *std::min_element(stamps.begin(), stamps.end());
            ns low = integer(opts.range.at("start"));
            valid(low >= 0, "negative range");
            u64 high = UINT64_MAX;
            if (opts.range.contains("end_exclusive")) {
                ns end = integer(opts.range.at("end_exclusive"));
                valid(end > low, "invalid range");
                high = u64(end);
            }
            order.erase(std::remove_if(order.begin(), order.end(),
                                       [&](u64 i) {
                                           auto dt = u64(stamps[i]) - u64(origin);
                                           return stamps[i] < origin || dt < u64(low) || dt >= high;
                                       }),
                        order.end());
        }
        if (opts.order == "time")
            std::stable_sort(order.begin(), order.end(),
                             [&](u64 a, u64 b) { return stamps[a] < stamps[b]; });
    }
    valid(!order.empty(), "no rows in selection");
    std::set<string> allLoss;
    for (auto i : order) {
        checkpoint(s.cancel);
        auto f = decode(s, t, i, opts.cfg);
        if (imu) {
            require(f.data.size() == 56, "IMU length");
            if (opts.imuFrdToFlu)
                rotateImuFrdToFlu(f.data);
            if (format == "imu-bin")
                file.write((char *)f.data.data(), 56);
            else {
                file << std::setprecision(17) << f.time;
                for (int k = 1; k <= 6; k++) {
                    double val = axis(f.data.data() + k * 8);
                    if (opts.originalUnits) {
                        auto &units = f.layout.at("source_units");
                        if (k <= 3 && units.at("acceleration") == "g")
                            val /= 9.80665;
                        if (k > 3 && units.at("angular_velocity") != "rad/s")
                            val /= 0.017453292519943295;
                    }
                    file << (format == "csv" ? ',' : ' ') << val;
                }
                file << '\n';
            }
            continue;
        }
        u64 ordinal = s.sbin ? s.sbin->at(t.name, i).ordinal : i;
        vector<string> losses;
        auto ext = camera ? f.layout.at("codec").get<string>() : "raw";
        if (format == "png" && ext != "png") {
            auto im = decodeImage(borrow(f.data), f.layout);
            auto data = pngData(im, f.layout.value("big_endian", false));
            f.data = std::move(data);
            ext = "png";
        }
        if (format == "jpeg") {
            auto im = decodeImage(borrow(f.data), f.layout);
            auto data = jpeg(im, opts.quality);
            f.data = std::move(data);
            ext = "jpeg";
            losses.push_back("JPEG quality " + to_string(opts.quality));
        }
        if (format == "pcd")
            ext = "pcd";
        if (format == "xyzi")
            ext = "bin";
        valid(ext == "raw" || ext == "nv12" || ext == "jpeg" || ext == "jxl" || ext == "png" || ext == "pcd" ||
                  ext == "bin",
              "invalid codec");
        auto name =
            (f.timed ? to_string(f.time) : "untimed") + "_" + to_string(ordinal) + "." + ext;
        std::ofstream frame;
        frame.exceptions(std::ios::badbit | std::ios::failbit);
        frame.open(dir / name, std::ios::binary);
        if (!camera && format != "original")
            cloudData(frame, f, format, opts, losses, s.cancel);
        else
            frame.write((char *)f.data.data(), f.data.size());
        frame.close();
        auto record = s.sbin                 ? s.sbin->at(t.name, i).record_ns
                      : t.encoding == "file" ? std::optional<ns>{}
                                             : std::optional<ns>(t.rows[i].record);
        file << Json{{"file", name},
                     {"ordinal", to_string(ordinal)},
                     {"time_ns", f.timed ? Json(to_string(f.time)) : Json(nullptr)},
                     {"header_ns", f.header ? Json(to_string(*f.header)) : Json(nullptr)},
                     {"record_ns", record ? Json(to_string(*record)) : Json(nullptr)},
                     {"timebase", f.base ? Json(to_string(*f.base)) : Json(nullptr)},
                     {"source_layout", f.layout},
                     {"format", format},
                     {"losses", losses}}
                    .dump()
             << '\n';
        allLoss.insert(losses.begin(), losses.end());
    }
    file.close();
    checkpoint(s.cancel);
#ifdef _WIN32
    fs::rename(imu ? dir / "data" : dir, out);
#else
    if (imu)
        fs::create_hard_link(dir / "data", out);
    else
        fs::rename(dir, out);
#endif
    Json report = {{"written", to_string(order.size())},
                   {"format", format},
                   {"order", opts.order},
                   {"losses", allLoss},
                   {"units", opts.originalUnits ? s.options.at("units") : Json(nullptr)}};
    if (opts.imuFrdToFlu)
        markFluAxes(report);
    return report;
}
Json extract(Source &s, const Topic &t, const Path &p, string format, bool lossy) {
    ExportOptions o;
    o.allowLossy = lossy;
    return extractStream(s, t, p, format, o);
}
} // namespace studio
