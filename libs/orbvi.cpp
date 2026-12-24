#include "wire.hpp"
#include <slambin/orbvi.hpp>
#include <sstream>

namespace studio {
// A physical CDR group is shared by four logical channels. Retain only the last
// message, and never publish a partial parse if one of the four frames is bad.
struct OrbviSource {
    struct Slice {
        Json layout;
        size_t offset = 0, size = 0;
    };
    std::array<Slice, 4> frames;
    vector<std::array<unsigned, 4>> lengths;
    Buffer bytes;
    ns stamp = 0;
    u64 row = UINT64_MAX;
};

namespace {
bool compatible(const string &definition) {
    // Humble/SQLite often has no embedded definitions. Check the wire layout
    // on every read regardless of whether a ros2msg definition was present.
    if (definition.empty())
        return true;
    std::istringstream lines(definition);
    string line, section = "ImageGroup", group, frame;
    while (std::getline(lines, line)) {
        line.resize(std::min(line.size(), line.find('#')));
        std::istringstream words(line);
        string type, name;
        if (!(words >> type >> name))
            continue;
        if (type == "MSG:") {
            section = name.substr(name.rfind('/') + 1);
            continue;
        }
        if (line.find('=') != string::npos)
            continue;
        if (section == "ImageGroup" || section == "ImageFrame")
            (section == "ImageGroup" ? group : frame) +=
                type.substr(type.rfind('/') + 1) + " " + name + ";";
    }
    return group ==
               "Header header;uint64 group_sequence;uint64 boot_id;uint8[16] session_id;"
               "uint8 sync_state;uint8 clock_domain;uint8 device_time_source;uint8 selected_time_source;"
               "uint64 sync_generation;uint32 sync_age_ms;uint64 estimated_error_ns;"
               "bool absolute_time_valid;bool sensor_time_mapping_valid;"
               "uint64[4] raw_timestamp_ns;uint64[4] synchronized_timestamp_ns;"
               "uint32[4] exposure_duration_us;bool[4] exposure_duration_valid;ImageFrame[4] frames;" &&
           (frame.empty() ||
            frame == "Header header;uint32 camera_id;uint32 width;uint32 height;string encoding;"
                     "uint32 stride_y;uint32 stride_uv;uint8[] data;");
}

void parseGroup(OrbviSource &group) {
    detail::Wire w(group.bytes, true);
    auto flag = [&]() {
        auto value = w.get(1);
        require(value <= 1, "ORBVI invalid boolean");
        return bool(value);
    };
    group.stamp = w.headerStamp();
    Json meta = {{"frame_id", w.text()}};
    meta["group_sequence"] = to_string(w.get(8));
    meta["boot_id"] = to_string(w.get(8));
    for (int n = 0; n < 16; ++n)
        meta["session_id"].push_back(w.get(1));
    for (auto key : {"sync_state", "clock_domain", "device_time_source", "selected_time_source"})
        meta[key] = w.get(1);
    meta["sync_generation"] = to_string(w.get(8));
    meta["sync_age_ms"] = w.get();
    meta["estimated_error_ns"] = to_string(w.get(8));
    meta["absolute_time_valid"] = flag();
    meta["sensor_time_mapping_valid"] = flag();
    for (auto key : {"raw_timestamp_ns", "synchronized_timestamp_ns"})
        for (int n = 0; n < 4; ++n)
            meta[key].push_back(to_string(w.get(8)));
    for (int n = 0; n < 4; ++n)
        meta["exposure_duration_us"].push_back(w.get());
    for (int n = 0; n < 4; ++n)
        meta["exposure_duration_valid"].push_back(flag());

    for (unsigned i = 0; i < group.frames.size(); ++i) {
        const auto label = "ORBVI frames[" + to_string(i) + "]: ";
        require(w.headerStamp() == group.stamp, label + "Header.stamp differs from group");
        auto frameId = w.text();
        require(w.get() == i, label + "unexpected camera_id");
        const auto width = w.get(), height = w.get();
        require(w.text() == "nv12", label + "expected nv12");
        auto y = w.get(), uv = w.get(), bytes = w.get();
        require(width && height && !(width % 2) && !(height % 2) &&
                    y >= width && uv >= width && y * height <= bytes &&
                    uv * (height / 2) == bytes - y * height,
                label + "invalid NV12 dimensions/strides/length");
        auto &part = group.frames[i];
        part.offset = w.pos;
        part.size = size_t(bytes);
        w.take(part.size);
        part.layout = {{"codec", "nv12"}, {"encoding", "nv12"}, {"camera_id", i},
                       {"frame_id", frameId}, {"width", width}, {"height", height},
                       {"stride_y", y}, {"stride_uv", uv}, {"orbvi", meta}};
    }
    require(group.bytes.size() - w.pos <= 3, "ORBVI unexpected CDR tail");
}
} // namespace

void expandOrbvi(Source &source) {
    vector<Topic> inputs;
    inputs.swap(source.topics);
    for (auto &input : inputs) {
        if (input.type != orbvi::messageType || input.encoding != "cdr") {
            source.topics.push_back(std::move(input));
            continue;
        }
        if (!compatible(input.definition)) {
            input.reason = "ORBVI ImageGroup 消息定义不兼容";
            source.topics.push_back(std::move(input));
            continue;
        }
        auto shared = std::make_shared<OrbviSource>();
        for (unsigned camera = 0; camera < 4; ++camera) {
            auto t = input;
            t.orbvi = shared;
            t.camera = camera;
            t.groupTopic = input.name;
            t.name += "/frames/" + to_string(camera);
            t.key += "|camera=" + to_string(camera);
            t.kind = Kind::Image;
            t.reason.clear();
            source.topics.push_back(std::move(t));
        }
    }
}

static OrbviSource &groupAt(Source &source, const Topic &t, u64 row) {
    auto &cache = *t.orbvi;
    if (cache.row != row) {
        cache.row = UINT64_MAX;
        cache.bytes = source.read(t, row);
        parseGroup(cache);
        cache.row = row;
    }
    return cache;
}

unsigned orbviPayloadSize(Source &source, const Topic &t, u64 row) {
    auto &lengths = t.orbvi->lengths;
    if (lengths.empty())
        lengths.resize(t.rows.size());
    auto &sizes = lengths.at(row);
    if (!sizes.at(t.camera)) {
        auto &group = groupAt(source, t, row);
        for (size_t i = 0; i < group.frames.size(); ++i)
            sizes[i] = unsigned(group.frames[i].size);
    }
    return sizes[t.camera];
}

Frame readOrbvi(Source &source, const Topic &t, u64 row) {
    auto &cache = groupAt(source, t, row);
    auto &part = cache.frames.at(t.camera);
    Frame f;
    f.header = cache.stamp;
    f.layout = part.layout;
    auto start = cache.bytes.begin() + part.offset;
    f.data.assign(start, start + part.size);
    return f;
}
} // namespace studio
