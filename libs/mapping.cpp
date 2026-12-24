#include "source.hpp"
#include <yaml-cpp/yaml.h>
#include <charconv>
#include <fstream>
#include <regex>

namespace studio {
ns integer(const Json &j) {
    if (j.is_number_integer() && !j.is_number_unsigned())
        return j.get<ns>();
    valid(j.is_string() || j.is_number_unsigned(), "expected integer ns");
    string text = j.is_string() ? j.get<string>() : j.dump();
    ns result;
    auto end = text.data() + text.size();
    auto p = std::from_chars(text.data(), end, result);
    valid(p.ec == std::errc() && p.ptr == end, "invalid or overflowing integer: " + text);
    return result;
}
namespace {
Json parse(const YAML::Node &node, int depth, size_t &left) {
    valid(depth < 32 && left--, "YAML limit");
    if (node.IsMap()) {
        Json j = Json::object();
        for (auto pair : node) {
            auto k = pair.first.as<string>();
            valid(!j.contains(k), "duplicate YAML key");
            j[k] = parse(pair.second, depth + 1, left);
        }
        return j;
    }
    if (node.IsSequence()) {
        Json a = Json::array();
        for (auto v : node)
            a.push_back(parse(v, depth + 1, left));
        return a;
    }
    if (node.IsNull())
        return nullptr;
    string v = node.Scalar();
    if (node.Tag() != "!") {
        if (v == "true" || v == "false")
            return v == "true";
        if (!v.empty() && v.find_first_not_of("0123456789") == string::npos && v.size() < 19)
            return std::stoull(v);
    }
    return v;
}
string category(const Topic &t) {
    return t.kind == Kind::Imu ? "imu" : t.kind == Kind::Image ? "image" : "cloud";
}
void keys(const Json &j, const std::set<string> &allowed) {
    valid(j.is_object(), "expected mapping");
    for (auto &item : j.items())
        valid(allowed.count(item.key()), "unknown mapping key " + item.key());
}
} // namespace
Json yaml(const Path &p) try {
    valid(fs::file_size(p) <= 16 << 20, "configuration size");
    std::ifstream in(p, std::ios::binary);
    size_t left = 200000;
    return parse(YAML::Load(in), 0, left);
} catch (const YAML::Exception &e) {
    throw Error(2, "yaml", e.what());
}
Json suggestion(Source &s) {
    Json channels = Json::array();
    std::map<string, unsigned> ids;
    for (auto &t : s.topics) {
        string kind = category(t);
        string stem = kind == "image" ? "cam" : kind == "cloud" ? "lidar" : "imu";
        Json c = {{"topic", t.name},
                  {"type", t.type},
                  {"stream_key", t.key},
                  {"enabled", t.reason.empty()}};
        if (t.reason.empty()) {
            c["kind"] = kind;
            c["id"] = stem + to_string(ids[stem]++);
            if (s.sbin || t.encoding == "file") {
                c["id"] = t.name;
                c["time_source"] = s.sbin ? "selected" : "file";
                c["clock_id"] = s.options.value("clock_id", "source");
                if (s.sbin)
                    for (auto &ch : s.sbin->channels())
                        if (ch.id == t.name)
                            c["clock_id"] = ch.meta.value("clock_id", "source");
            }
            if (t.kind == Kind::Livox)
                c["point_time"] = {{"field", "offset_time"},
                                   {"unit", "ns"},
                                   {"kind", "relative"},
                                   {"base", "timebase"}};
        }
        channels.push_back(c);
    }
    return {{"version", 1},
            {"name", "SensorStudio"},
            {"defaults", {{"clock_id", "source"}, {"time_source", "header"}}},
            {"channels", channels}};
}
Json validate(Source &s, const Json &map) try {
    keys(map,
         {"version", "name", "match", "on_conflict", "default_enabled", "defaults", "channels"});
    valid(map.at("version") == 1 && !map.value("default_enabled", false) &&
              map.value("match", "exact_topic_and_normalized_type") ==
                  "exact_topic_and_normalized_type" &&
              map.value("on_conflict", "require_review") == "require_review",
          "mapping version or policy");
    const auto &defs = map.at("defaults");
    keys(defs, {"clock_id", "time_source", "on_missing_time", "zero_policy"});
    valid(defs.value("on_missing_time", "error") == "error" &&
              defs.value("zero_policy", "keep_and_flag") == "keep_and_flag",
          "unsupported timestamp policy");
    std::set<string> ids, selected;
    std::map<const OrbviSource *, std::pair<string, string>> groupClocks;
    Json result = Json::array(), ignored = Json::array();
    static const std::regex pattern("[A-Za-z][A-Za-z0-9_]{0,30}");
    for (auto c : map.at("channels")) {
        keys(c, {"topic", "type", "id", "kind", "enabled", "codec", "units", "clock_id",
                 "time_source", "semantic", "layout", "image_layout", "point_time", "stream_key"});
        if (!c.at("enabled").get<bool>())
            continue;
        auto &t = s.find(c.at("topic"), c.at("type"), c.value("stream_key", ""));
        valid(t.reason.empty(), t.name + " " + t.reason);
        valid(selected.insert(t.key).second, "duplicate input " + t.name);
        string id = c.at("id");
        valid(std::regex_match(id, pattern), "invalid alias " + id);
        for (char &ch : id)
            ch = char(std::tolower((unsigned char)ch));
        valid(ids.insert(id).second, "duplicate alias " + id);
        valid(c.at("kind") == category(t) && c.value("codec", "preserve") == "preserve",
              "incompatible decoder");
        if (c.contains("image_layout"))
            valid(t.kind == Kind::Image && (t.encoding == "cdr" || t.encoding == "ros1"),
                  "image layout confirmation is for ROS images");
        if (c.contains("units"))
            valid(t.kind == Kind::Imu &&
                      c["units"] == Json{{"acceleration", "m/s^2"}, {"angular_velocity", "rad/s"}},
                  "nonstandard ROS IMU units");
        c["time_source"] = c.value("time_source", defs.value("time_source", "header"));
        c["clock_id"] = c.value("clock_id", defs.value("clock_id", ""));
        valid(!c["clock_id"].get<string>().empty(), "missing clock_id");
        if (t.orbvi) {
            std::pair<string, string> basis{c.at("clock_id").get<string>(),
                                            c.at("time_source").get<string>()};
            auto entry = groupClocks.emplace(t.orbvi.get(), basis);
            valid(entry.first->second == basis, "ORBVI 同组相机需使用相同的时钟域和时间来源");
        }
        c["stream_key"] = t.key;
        for (auto row : {size_t(0), t.rows.size() / 2, t.rows.size() - 1}) {
            auto f = decode(s, t, row, c);
            if (t.kind == Kind::PointCloud2 && !c.contains("layout")) {
                Json fields = Json::array();
                static const char *tags[] = {"",    "i8",  "u8",  "i16", "u16",
                                             "i32", "u32", "f32", "f64"};
                for (auto &v : f.layout.at("fields"))
                    fields.push_back({v[0], tags[v[2].get<unsigned>()], v[1], v[3]});
                c["layout"] = {{"point_step", f.layout.at("point_step")},
                               {"big_endian", f.layout.at("big_endian")},
                               {"fields", fields}};
            }
        }
        result.push_back(c);
    }
    valid(!result.empty(), "no enabled channel");
    for (auto &t : s.topics)
        if (!selected.count(t.key))
            ignored.push_back(t.name);
    return {{"channels", result}, {"ignored", ignored}};
} catch (const Json::exception &e) {
    throw Error(2, "mapping", e.what());
}
} // namespace studio
