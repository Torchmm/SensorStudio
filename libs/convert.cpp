#include "codecs.hpp"
#include "imu_axes.hpp"
#include <slambin/writer.hpp>
#include <queue>
#include <chrono>

namespace studio {
namespace {
ns plus(ns a, ns b) {
    valid(b >= 0 ? a <= INT64_MAX - b : a >= INT64_MIN - b, "range overflow");
    return a + b;
}
struct Stream {
    const Topic *topic;
    Json cfg;
    unsigned slot;
    u64 index = 0, written = 0;
    bool jxl = false, rotateImu = false;
    u64 compressed = 0, rawBytes = 0, storedBytes = 0;
    string fallback;
    std::optional<ns> low, high;
    auto key() const {
        auto &r = topic->rows[index];
        return std::make_pair(r.volume, r.offset);
    }
};
void checkjob(const Json &j) {
    static const std::set<string> keys = {"version",   "source",    "mapping", "channels",
                                          "output",    "format",    "range",   "compression",
                                          "overwrite", "on_invalid", "chunking"};
    for (auto &it : j.items())
        valid(keys.count(it.key()), "unknown job key " + it.key());
    valid(j.at("version") == 1 &&
              (j.at("format") == "slambin.v1.2" || j.at("format") == "slambin.v1.1") &&
              j.value("on_invalid", "fail") == "fail" && !j.value("overwrite", false),
          "version, format, fail or overwrite policy");
    if (j.contains("compression")) {
        auto &c = j.at("compression");
        auto distance = c.at("image").at("distance"), level = c.at("cloud").at("level");
        valid((distance.is_null() || distance.is_number_integer()) &&
                  (level.is_null() || level.is_number_integer()),
              "integer compression values");
        auto expected = profile(c.at("preset"), distance.is_null() ? 0 : distance.get<int>(),
                                c.at("allow_lossy_images"), level.is_null() ? 3 : level.get<int>());
        valid(c == expected, "inconsistent compression policy");
    }
}
} // namespace
ChunkLimits chunkLimits(const Json &config) {
    ChunkLimits limits;
    valid(config.is_object(), "expected chunking object");
    for (const auto &opt : config.items()) {
        auto n = integer(opt.value());
        valid(n > 0, "chunk limits must be positive");
        if (opt.key() == "span_ns")
            limits.spanNs = u64(n);
        else if (opt.key() == "max_bytes")
            limits.bytes = u64(n);
        else
            valid(false, "unknown chunk limit " + opt.key());
    }
    return limits;
}
Json convert(Source &s, Json job, Path output, const Json &map, const Json &range,
             Progress progress, const std::set<string> &frdToFlu) try {
    auto start = std::chrono::steady_clock::now();
    checkjob(job);
    auto config = job.value("compression", profile("archive"));
    string preset = config["preset"];
    int distance =
        config["image"]["distance"].is_null() ? 0 : config["image"]["distance"].get<int>();
    valid(!s.sbin, "use clip for stored data");
    auto enabled = validate(s, map.contains("channels") ? map : suggestion(s)).at("channels");
    auto ids = job.at("channels").get<vector<string>>();
    std::set<string> wanted(ids.begin(), ids.end());
    valid(!wanted.empty() && wanted.size() == ids.size(), "empty/duplicate channel id");
    for (const auto &id : frdToFlu) {
        valid(wanted.count(id) && std::any_of(enabled.begin(), enabled.end(), [&](const Json &c) {
                  return c.at("id") == id && c.at("kind") == "imu";
              }), "未选中或不是 IMU 通道 " + id);
    }
    std::set<string> clocks;
    for (auto &c : enabled)
        clocks.insert(c.at("clock_id").get<string>());
    valid(clocks.size() == 1, "multiple clocks: split jobs or select common record time");
    std::optional<ns> low, high, origin;
    std::map<const Topic *, vector<ns>> stamps;
    auto includes = [&](ns stamp) { return (!low || stamp >= *low) && (!high || stamp < *high); };
    if (!range.is_null()) {
        valid(range.is_object() && range.at("mode") == "relative_ns", "range mode");
        for (auto &it : range.items())
            valid(it.key() == "mode" || it.key() == "start" || it.key() == "end_exclusive" ||
                      it.key() == "origin_ns",
                  "unknown range key");
        if (range.contains("origin_ns"))
            origin = integer(range.at("origin_ns"));
        ns earliest = INT64_MAX;
        for (auto &c : enabled) {
            if (origin && !wanted.count(c.at("id").get<string>()))
                continue;
            auto &topic = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
            auto &times = stamps[&topic];
            times.reserve(topic.rows.size());
            string source = c.at("time_source");
            string stage = "时间索引 · " + c.at("id").get<string>();
            for (u64 i = 0; i < topic.rows.size(); ++i) {
                checkpoint(s.cancel);
                if (progress)
                    progress(stage, i, topic.rows.size());
                ns stamp = topic.encoding == "file" ? decode(s, topic, i, c).time
                           : source == "record"     ? topic.rows[i].record
                                                    : rosTime(s, topic, i, source == "timebase");
                times.push_back(stamp);
                earliest = std::min(earliest, stamp);
            }
        }
        if (!origin)
            origin = earliest;
        low = plus(*origin, integer(range.at("start")));
        if (range.contains("end_exclusive") && !range["end_exclusive"].is_null()) {
            high = plus(*origin, integer(range.at("end_exclusive")));
            valid(*low < *high, "empty range");
        }
    }
    Writer writer(output, s.cancel, 0, chunkLimits(job.value("chunking", Json::object())));
    vector<Stream> streams;
    for (auto &c : enabled) {
        string id = c.at("id");
        if (!wanted.erase(id))
            continue;
        auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
        Json meta = {{"source_topic", t.orbvi ? t.groupTopic : t.name},
                     {"source_type", t.type},
                     {"original_type", t.original},
                     {"source_encoding", t.encoding},
                     {"sources", t.sources},
                     {"source_id", s.path.filename().u8string()},
                     {"clock_id", c.at("clock_id")},
                     {"time_source", c.at("time_source")},
                     {"mapping", c},
                     {"losses", Json::array()},
                     {"preset", preset},
                     {"compression", config}};
        bool rotateImu = frdToFlu.count(id) != 0;
        if (rotateImu)
            markFluAxes(meta);
        if (t.orbvi)
            meta["camera_id"] = t.camera;
        bool encode = false;
        string fallback;
        if (t.kind == Kind::Image && preset != "original") {
            u64 before = 0, after = 0;
            string stage = "图像试压 · " + id;
            for (u64 i = 0; i < t.rows.size(); i++) {
                checkpoint(s.cancel);
                if (progress)
                    progress(stage, i, t.rows.size());
                if (low && !includes(stamps.at(&t).at(i)))
                    continue;
                auto f = decode(s, t, i, c);
                if ((low && f.time < *low) || (high && f.time >= *high))
                    continue;
                try {
                    auto packed = encodeImage(f, distance);
                    before += f.data.size();
                    after += packed.data.size();
                } catch (const Error &e) {
                    fallback = to_string(i) + " " + e.what();
                    break;
                }
            }
            encode = fallback.empty() && before > 0 && (distance || after < before);
            if (!encode && fallback.empty())
                fallback = before ? "no channel size benefit" : "no selected frames";
            meta["fallback"] = fallback;
            meta["trial_bytes"] = to_string(after);
            if (encode && distance)
                meta["losses"].push_back("JPEG XL D" + to_string(distance));
        }
        if (origin)
            meta["origin_ns"] = to_string(*origin);
        streams.push_back({&t, c, writer.add(id, encode ? Kind::Jxl : t.kind, meta)});
        streams.back().jxl = encode;
        streams.back().rotateImu = rotateImu;
        streams.back().fallback = fallback;
    }
    valid(wanted.empty(), "unknown or disabled channel");
    auto later = [](const Stream *a, const Stream *b) { return a->key() > b->key(); };
    std::priority_queue<Stream *, vector<Stream *>, decltype(later)> queue(later);
    u64 scanned = 0, rows = 0;
    for (auto &st : streams) {
        rows += st.topic->rows.size();
        queue.push(&st);
    }
    while (!queue.empty()) {
        auto &st = *queue.top();
        queue.pop();
        auto &t = *st.topic;
        auto row = st.index;
        checkpoint(s.cancel);
        if (progress)
            progress("转换记录", scanned, rows);
        ++scanned;
        if (low && !includes(stamps.at(&t).at(row))) {
            if (++st.index < t.rows.size())
                queue.push(&st);
            continue;
        }
        auto f = decode(s, t, row, st.cfg);
        require(!low || f.time == stamps.at(&t).at(row),
                "source timestamp changed during conversion");
        valid(f.timed, "文件无明确时间，需确认时间来源");
        if ((!low || f.time >= *low) && (!high || f.time < *high)) {
            if (st.rotateImu) {
                rotateImuFrdToFlu(f.data);
                rotateImuLayout(f.layout);
            }
            st.rawBytes += f.data.size();
            bool shuffled = false;
            if (st.jxl) {
                auto packed = encodeImage(f, distance);
                f.data.swap(packed.data);
                f.layout = std::move(packed.layout);
            }
            if ((t.kind == Kind::Livox || t.kind == Kind::PointCloud2) && preset != "original")
                shuffled = encodeCloud(f, config["cloud"]["level"]);
            st.compressed += shuffled || st.jxl;
            st.storedBytes += f.data.size();
            writer.append(
                st.slot,
                {row, f.time, f.header,
                 t.encoding == "file" ? std::optional<ns>{} : std::optional<ns>{t.rows[row].record},
                 f.base},
                f.data.data(), f.data.size(), f.layout, shuffled);
            st.low = std::min(st.low.value_or(f.time), f.time);
            st.high = std::max(st.high.value_or(f.time), f.time);
            ++st.written;
        }
        if (++st.index < t.rows.size())
            queue.push(&st);
    }
    valid(std::any_of(streams.begin(), streams.end(), [](auto &st) { return st.written != 0; }),
          "empty selection");
    if (progress)
        progress("写入时间块、生成索引与校验", 0, 0);
    auto total = writer.finish();
    Json report = {{"status", "complete"},
                   {"format", "slambin.v1.2"},
                   {"requested_format", job.at("format")},
                   {"chunk_count", writer.chunkCount()},
                   {"output", output.filename().u8string()},
                   {"written", to_string(total)},
                   {"bytes", to_string(fs::file_size(output))},
                   {"preset", preset}};
    for (auto &st : streams) {
        report["channels"].push_back(
            {{"id", st.cfg.at("id")},
             {"input", to_string(st.index)},
             {"selected", to_string(st.written)},
             {"skipped", "0"},
             {"failed", "0"},
             {"actual_codec", st.jxl ? "jxl" : st.topic->kind == Kind::Imu ? "imu56" :
                              st.compressed == 0 ? "preserve" :
                              st.compressed == st.written ? "byte_shuffle_zstd" : "mixed_raw_zstd"},
             {"compressed", to_string(st.compressed)},
             {"payload_before", to_string(st.rawBytes)},
             {"payload_after", to_string(st.storedBytes)},
             {"lossy", st.jxl && distance > 0},
             {"fallback", st.fallback},
             {"written", to_string(st.written)},
             {"filtered", to_string(st.index - st.written)},
             {"first_ns", st.low ? Json(to_string(*st.low)) : Json(nullptr)},
             {"last_ns", st.high ? Json(to_string(*st.high)) : Json(nullptr)}});
        if (st.rotateImu)
            markFluAxes(report["channels"].back());
    }
    report["elapsed_ms"] =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return report;
} catch (const Error &) {
    throw;
} catch (const Json::exception &e) {
    throw Error(2, "config", e.what());
} catch (const std::exception &e) {
    checkpoint(s.cancel);
    throw Error(5, "write", e.what());
}
Json clip(const Reader &db, const Path &out, const vector<string> &ids, const Json &range,
          Cancel stop, Progress progress, ChunkLimits limits, const std::set<string> &frdToFlu) {
    auto start = std::chrono::steady_clock::now();
    valid(!ids.empty(), "no selection");
    std::set<string> wanted(ids.begin(), ids.end());
    valid(wanted.size() == ids.size(), "duplicate channel");
    for (const auto &id : frdToFlu)
        valid(wanted.count(id), "未选中 IMU 通道 " + id);
    ns origin = INT64_MAX;
    string clock;
    for (auto &c : db.channels())
        if (wanted.count(c.id)) {
            string domain = c.meta.at("clock_id");
            valid(!domain.empty() && (clock.empty() || clock == domain), "clock conflict");
            clock = domain;
        }
    // Selecting fewer output streams does not move the origin of the recording.
    if (!range.is_null() && !range.contains("origin_ns"))
        for (auto &c : db.channels()) {
            if (c.meta.at("clock_id") != clock)
                continue;
            db.scan({c.id}, [&](const Record &r) {
                origin = std::min(origin, r.t);
                return false;
            });
        }
    ns lo = INT64_MIN;
    std::optional<ns> hi;
    if (!range.is_null()) {
        valid(range.at("mode") == "relative_ns", "expected relative_ns");
        if (range.contains("origin_ns"))
            origin = integer(range.at("origin_ns"));
        lo = plus(origin, integer(range.at("start")));
        if (range.contains("end_exclusive"))
            hi = plus(origin, integer(range.at("end_exclusive")));
        valid(!hi || lo < *hi, "empty range");
    }
    Writer w(out, stop, 0, limits);
    u64 kept = 0;
    Json channels = Json::array();
    for (auto &c : db.channels())
        if (wanted.erase(c.id)) {
            auto meta = c.meta;
            bool rotateImu = frdToFlu.count(c.id) != 0;
            if (rotateImu) {
                valid(c.kind == Kind::Imu, "不是 IMU 通道 " + c.id);
                markFluAxes(meta);
            }
            if (!range.is_null())
                meta["origin_ns"] = to_string(origin);
            unsigned slot = w.add(c.id, c.kind, std::move(meta));
            u64 before = kept, bytes = 0;
            std::optional<ns> first, last;
            string stage = "裁剪 · " + c.id;
            for (u64 i = 0; i < c.count; i++) {
                checkpoint(stop);
                if (progress)
                    progress(stage, i, c.count);
                auto r = db.at(c.id, i);
                if (r.t < lo || (hi && r.t >= *hi))
                    continue;
                if (rotateImu) {
                    auto stored = r.stored();
                    Buffer data(stored.data(), stored.data() + stored.size);
                    auto layout = r.layout();
                    rotateImuFrdToFlu(data);
                    rotateImuLayout(layout);
                    w.append(slot, {r.ordinal, r.t, r.header_ns, r.record_ns, r.timebase},
                             data.data(), data.size(), layout);
                } else
                    w.appendStored(slot, r);
                ++kept;
                bytes += r.storedSize();
                first = std::min(first.value_or(r.t), r.t);
                last = std::max(last.value_or(r.t), r.t);
            }
            channels.push_back({{"id", c.id},
                                {"input", to_string(c.count)},
                                {"written", to_string(kept - before)},
                                {"filtered", to_string(c.count - (kept - before))},
                                {"payload_after", to_string(bytes)},
                                {"first_ns", first ? Json(to_string(*first)) : Json(nullptr)},
                                {"last_ns", last ? Json(to_string(*last)) : Json(nullptr)}});
            if (rotateImu)
                markFluAxes(channels.back());
        }
    valid(wanted.empty() && kept, "unknown channels or empty range");
    if (progress)
        progress("写入时间块、生成索引与校验", 0, 0);
    auto count = w.finish();
    return {{"status", "complete"},
            {"written", to_string(count)},
            {"mode", frdToFlu.empty() ? "copy_stored" : "copy_stored_with_imu_rotation"},
            {"format", "slambin.v1.2"},
            {"input_format", db.format()},
            {"chunk_count", w.chunkCount()},
            {"channels", channels},
            {"output", out.filename().u8string()},
            {"bytes", to_string(fs::file_size(out))},
            {"elapsed_ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                 .count()}};
}
Json verify(const Path &p, bool full) try {
    Reader db(p);
    u64 count = 0;
    if (full)
        db.verify();
    for (auto &c : db.channels()) {
        count += c.count;
        if (full)
            for (u64 i = 0; i < c.count; i++) {
                auto r = db.at(c.id, i);
                try {
                    switch (c.kind) {
                    case Kind::Imu:
                        r.imu();
                        break;
                    case Kind::Image:
                    case Kind::Jxl:
                        r.image();
                        break;
                    case Kind::PointCloud2:
                    case Kind::Livox:
                        r.cloud();
                        break;
                    }
                } catch (const std::exception &e) {
                    throw Error(7, "decode", e.what(), c.id, to_string(r.ordinal));
                }
            }
    }
    return {{"status", full ? "verified" : "directory only"},
            {"format", db.format()},
            {"chunk_count", db.chunkCount()},
            {"count", to_string(count)},
            {"channels", db.channels().size()}};
} catch (const Error &) {
    throw;
} catch (const std::exception &e) {
    throw Error(7, "verify", e.what());
}
} // namespace studio
