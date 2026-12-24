#include "codecs.hpp"
#include <charconv>
#include <sstream>
#include <cstring>
#include <regex>
#include <iomanip>
#include <png.h>
#include <random>

namespace studio {
namespace {
string extension(const Path &p) {
    auto x = p.extension().u8string();
    for (char &c : x)
        c = char(std::tolower((unsigned char)c));
    return x;
}
vector<string> tokens(string line) {
    for (auto &ch : line)
        if (ch == ',' || ch == ';')
            ch = ' ';
    std::istringstream in(line.substr(0, line.find('#')));
    vector<string> out;
    string x;
    while (in >> x)
        out.push_back(x);
    return out;
}
// Do not collapse empty comma/semicolon cells into their following column.
vector<string> imuTokens(string line) {
    if (line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
    auto pos = line.find('#');
    if (pos != string::npos) line.resize(pos);
    auto sep = line.find_first_of(",;");
    if (sep == string::npos) return tokens(line);
    vector<string> row;
    char delimiter = line[sep];
    for (size_t i = 0;;) {
        auto next = line.find(delimiter, i);
        auto cell = line.substr(i, next - i);
        auto start = cell.find_first_not_of(" \t\r");
        row.push_back(start == string::npos ? "" :
                      cell.substr(start, cell.find_last_not_of(" \t\r") - start + 1));
        if (next == string::npos) break;
        i = next + 1;
    }
    return row;
}
ns timestamp(string v, const string &unit) {
    static const std::map<string, int> places = {
        {"s", 9}, {"ms", 6}, {"us", 3}, {"μs", 3}, {"ns", 0}};
    valid(places.count(unit), "unknown timestamp unit");
    int digits = places.at(unit);
    auto dot = v.find('.');
    if (dot != string::npos) {
        valid(v.size() - dot - 1 <= size_t(digits), "excess time precision");
        digits -= int(v.size() - dot - 1);
        v.erase(dot, 1);
    }
    valid(!v.empty() && v != "-", "invalid decimal timestamp");
    return integer(v + string(digits, '0'));
}
double real(const string &x) {
    size_t end = 0;
    double d = std::stod(x, &end);
    require(end == x.size(), "invalid real number");
    return d;
}
void put(Buffer &b, u64 v, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        b.push_back(Byte(v >> (8 * i)));
}
u64 get(const Byte *p, unsigned n) {
    u64 v = 0;
    while (n)
        v = v * 256 + p[--n];
    return v;
}
double numberAt(const Byte *p) {
    auto bits = get(p, 8);
    double d;
    memcpy(&d, &bits, 8);
    return d;
}
Buffer load(const Path &path) {
    auto n = fs::file_size(path);
    require(n > 0 && n <= 512ull << 20, "file frame size");
    Buffer b(n);
    std::ifstream in(path, std::ios::binary);
    require(bool(in.read((char *)b.data(), n)), "short file");
    return b;
}
bool picture(const Path &p) {
    static const std::set<string> types = {".bmp", ".jpg", ".jpeg", ".png"};
    return types.count(extension(p));
}
void pcd(const Path &p, Frame &f) {
    std::ifstream in(p, std::ios::binary);
    std::map<string, vector<string>> h;
    string line;
    while (std::getline(in, line)) {
        auto cols = tokens(line);
        if (cols.empty())
            continue;
        h[cols[0]] = {cols.begin() + 1, cols.end()};
        if (cols[0] == "DATA")
            break;
    }
    auto n = [&](string key, size_t i = 0) {
        auto value = integer(h.at(key).at(i));
        require(value >= 0 && value <= UINT32_MAX, "invalid PCD dimension");
        return u64(value);
    };
    auto w = n("WIDTH"), height = n("HEIGHT"), points = n("POINTS");
    require(w * height == points && points, "PCD points");
    unsigned stride = 0;
    Json fields = Json::array();
    static const std::map<string, int> types = {{"I1", 1}, {"U1", 2}, {"I2", 3}, {"U2", 4},
                                                {"I4", 5}, {"U4", 6}, {"F4", 7}, {"F8", 8}};
    for (size_t i = 0; i < h.at("FIELDS").size(); i++) {
        auto size = n("SIZE", i), count = h.count("COUNT") ? n("COUNT", i) : 1;
        string k = h.at("TYPE").at(i) + to_string(size);
        require(types.count(k) && count && size * count <= UINT32_MAX - stride,
                "PCD field type or count");
        fields.push_back({h["FIELDS"][i], stride, types.at(k), count});
        stride += unsigned(size * count);
    }
    require(stride && points <= (512ull << 20) / stride, "PCD size");
    auto format = h.at("DATA").at(0);
    if (format == "binary") {
        f.data.resize(points * stride);
        require(bool(in.read((char *)f.data.data(), f.data.size())), "truncated PCD");
    } else if (format == "ascii") {
        for (size_t r = 0; r < points; r++)
            for (auto &field : fields) {
                unsigned type = field[2];
                unsigned bytes = type <= 2 ? 1 : type <= 4 ? 2 : type == 8 ? 8 : 4;
                for (unsigned j = 0; j < field[3].get<unsigned>(); j++) {
                    string token;
                    require(bool(in >> token), "PCD ASCII data");
                    if (type == 7) {
                        float val = float(real(token));
                        uint32_t v;
                        memcpy(&v, &val, 4);
                        put(f.data, v, 4);
                    } else if (type == 8) {
                        double val = real(token);
                        u64 v;
                        memcpy(&v, &val, 8);
                        put(f.data, v, 8);
                    } else {
                        auto val = integer(token);
                        auto max = ns(1) << (8 * bytes - (type % 2));
                        require(val >= ((type % 2) ? -max : 0) && val < max, "PCD integer range");
                        put(f.data, val, bytes);
                    }
                }
            }
    } else
        throw Error(3, "pcd", "compressed PCD unsupported");
    f.layout.update(Json{{"width", w},
                         {"height", height},
                         {"row_step", w * stride},
                         {"point_step", stride},
                         {"fields", fields},
                         {"big_endian", false},
                         {"is_dense", false},
                         {"viewpoint", h["VIEWPOINT"]}});
}
void bitmap(const Buffer &b, Frame &f) {
    require(b.size() >= 54 && b[0] == 'B' && b[1] == 'M' && get(&b[28], 2) == 24 &&
                get(&b[30], 4) == 0,
            "only uncompressed 24-bit BMP");
    auto offset = get(&b[10], 4), w = get(&b[18], 4);
    ns height = int32_t(get(&b[22], 4));
    auto h = u64(std::abs(height)), step = (3 * w + 3) & ~u64(3);
    require(offset <= b.size() && step && h && h <= (b.size() - offset) / step, "BMP bounds");
    for (u64 y = 0; y < h; y++) {
        auto p = b.begin() + offset + step * (height > 0 ? h - y - 1 : y);
        f.data.insert(f.data.end(), p, p + step);
    }
    f.layout.update(Json{{"codec", "raw"},
                         {"encoding", "bgr8"},
                         {"big_endian", false},
                         {"width", w},
                         {"height", h},
                         {"step", step}});
}
} // namespace
void Source::loose() {
    auto kind = options.value("source_kind", "");
    auto ext = extension(path);
    bool folder = fs::is_directory(path);
    Topic t;
    t.encoding = "file";
    t.fingerprint = "standalone-v1";
    if (folder || picture(path) || ext == ".pcd" || kind == "xyzi") {
        if (folder) {
            for (auto &e : fs::directory_iterator(path))
                if (e.is_regular_file() && picture(e.path()))
                    files.push_back(e.path());
            std::sort(files.begin(), files.end(), [](const Path &a, const Path &b) {
                auto key = [](const Path &f) {
                    auto v = f.stem().u8string();
                    auto k = v.find_last_not_of("0123456789") + 1;
                    return std::make_tuple(v.substr(0, k), v.size() - k, v);
                };
                return key(a) < key(b);
            });
        } else
            files.push_back(path);
        require(!files.empty(), "no image files");
        t.kind = folder || picture(path) ? Kind::Image : Kind::PointCloud2;
        t.name = t.kind == Kind::Image ? "cam0" : "lidar0";
        t.type = t.kind == Kind::Image ? "file/Image" : "file/PointCloud";
        for (unsigned i = 0; i < files.size(); ++i) {
            auto stem = files[i].stem().u8string();
            auto digits = stem.substr(stem.find_last_not_of("0123456789") + 1);
            std::optional<ns> time;
            if (options.contains("timestamps_ns"))
                time = integer(options.at("timestamps_ns").at(files[i].filename().u8string()));
            else if (options.contains("timestamp_ns") && files.size() == 1)
                time = integer(options.at("timestamp_ns"));
            else if (digits.size() >= 16)
                time = integer(digits);
            t.rows.push_back({time.value_or(0), time ? 1ull : 0ull, i});
        }
    } else if (ext == ".csv" || ext == ".txt" || kind == "imu_bin") {
        files.push_back(path);
        t.name = "imu0";
        t.kind = Kind::Imu;
        t.type = "file/Imu";
        input.open(path, std::ios::binary);
        require(bool(input), "open IMU");
        if (kind == "imu_bin") {
            require(fs::file_size(path) % 56 == 0, "IMU BIN length");
            Byte data[56];
            while (input.read((char *)data, 56))
                t.rows.push_back({ns(get(data, 8)), 56 * t.rows.size(), 0});
        } else {
            valid(options.contains("units") && options.contains("columns"),
                  "IMU text requires column and unit mapping");
            auto columns = options.at("columns").get<vector<string>>();
            valid(columns.size() == 7, "expected time and six axis names");
            valid(std::set<string>(columns.begin(), columns.end()).size() == 7, "duplicate IMU column");
            bool header = options.value("header", true);
            vector<size_t> index{0, 1, 2, 3, 4, 5, 6};
            if (options.contains("column_indices")) {
                valid(!header, "use named columns with a header");
                index = options.at("column_indices").get<vector<size_t>>();
                valid(index.size() == 7 && std::set<size_t>(index.begin(), index.end()).size() == 7,
                      "expected seven distinct IMU column indices");
            }
            string line;
            unsigned lineNo = 0;
            while (input) {
                checkpoint(cancel);
                auto off = input.tellg();
                if (!std::getline(input, line))
                    break;
                ++lineNo;
                auto v = imuTokens(line);
                if (v.empty())
                    continue;
                if (header) {
                    for (size_t i = 0; i < 7; i++) {
                        valid(std::count(v.begin(), v.end(), columns[i]) == 1,
                              "missing/ambiguous column " + columns[i]);
                        index[i] = std::find(v.begin(), v.end(), columns[i]) - v.begin();
                    }
                    header = false;
                    continue;
                }
                require(v.size() > *std::max_element(index.begin(), index.end()),
                        "short line " + to_string(lineNo));
                for (auto k : index)
                    require(!v[k].empty(), "empty IMU cell at line " + to_string(lineNo));
                t.rows.push_back(
                    {timestamp(v[index[0]], options.at("units").at(columns[0])), u64(off), lineNo});
            }
            options["index"] = index;
        }
        input.clear();
    } else
        throw Error(3, "inspect", "unsupported input or missing BIN layout");
    t.name = options.value("id", t.name);
    t.key = t.name;
    t.original = t.type;
    t.sources.push_back(path.filename().u8string());
    require(!t.rows.empty(), "empty input");
    topics.push_back(std::move(t));
}
unsigned filePayloadSize(const Source &s, const Topic &t, u64 row) {
    const auto &p = s.files.at(t.rows.at(row).volume);
    auto ext = extension(p);
    if (ext == ".bmp" || ext == ".pcd")
        return UINT32_MAX; // on-disk layout differs from the exported frame
    auto n = fs::file_size(p);
    require(n > 0 && n <= 512ull << 20, "file frame size");
    if (t.kind == Kind::PointCloud2)
        require(n % 16 == 0, "XYZI length");
    return unsigned(n);
}
Frame readFileFrame(Source &s, const Topic &t, u64 row) {
    auto loc = t.rows.at(row);
    auto &opts = s.options;
    Frame f;
    f.time = loc.record;
    if (t.kind == Kind::Imu) {
        auto &in = s.input;
        in.clear();
        in.seekg(loc.offset);
        if (opts.value("source_kind", "") == "imu_bin") {
            f.data.resize(56);
            require(bool(in.read((char *)f.data.data(), 56)), "truncated IMU");
        } else {
            string line;
            require(bool(std::getline(in, line)), "IMU row");
            auto v = imuTokens(line);
            auto units = opts.at("units");
            auto a = units.at("acceleration"), g = units.at("angular_velocity");
            valid((a == "m/s^2" || a == "g") && (g == "rad/s" || g == "deg/s" || g == "°/s"),
                  "unknown IMU unit");
            put(f.data, f.time, 8);
            for (int i = 1; i <= 6; i++) {
                double x = real(v.at(opts.at("index").at(i).get<size_t>()));
                if (i < 4 && a == "g")
                    x *= 9.80665;
                if (i >= 4 && g != "rad/s")
                    x *= 0.017453292519943295;
                u64 bits;
                memcpy(&bits, &x, 8);
                put(f.data, bits, 8);
            }
            f.layout["line"] = loc.volume;
            f.layout["source_units"] = units;
        }
        f.layout["accel_unit"] = "m/s^2";
        f.layout["gyro_unit"] = "rad/s";
    } else {
        f.timed = loc.offset != 0;
        Path p = s.files.at(loc.volume);
        f.layout["filename"] = p.filename().u8string();
        if (extension(p) == ".pcd")
            pcd(p, f);
        else {
            auto b = load(p);
            if (t.kind == Kind::PointCloud2) {
                require(b.size() % 16 == 0, "XYZI length");
                f.layout.update(Json{
                    {"width", b.size() / 16},
                    {"height", 1},
                    {"point_step", 16},
                    {"row_step", b.size()},
                    {"big_endian", false},
                    {"is_dense", false},
                    {"fields",
                     {{"x", 0, 7, 1}, {"y", 4, 7, 1}, {"z", 8, 7, 1}, {"intensity", 12, 7, 1}}}});
                f.data.swap(b);
            } else if (extension(p) == ".bmp")
                bitmap(b, f);
            else {
                f.layout["codec"] = extension(p) == ".png" ? "png" : "jpeg";
                f.data.swap(b);
                auto image = decodeImage(borrow(f.data), f.layout);
                f.layout["width"] = image.width;
                f.layout["height"] = image.height;
                f.layout["encoding"] = image.encoding;
            }
        }
    }
    return f;
}
} // namespace studio
