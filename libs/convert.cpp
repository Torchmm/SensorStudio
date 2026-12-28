#include "codecs.hpp"
#include "imu_axes.hpp"
#include "livox_time.hpp"
#include <slambin/writer.hpp>
#include <queue>
#include <chrono>
#include <deque>
#include <future>
#include <thread>

namespace studio {
namespace {
ns plus(ns a, ns b) {
    valid(b >= 0 ? a <= INT64_MAX - b : a >= INT64_MIN - b, "range overflow");
    return a + b;
}
u64 seal(Writer &writer, const Progress &progress) {
    if (!progress)
        return writer.finish();
    return writer.finishWithProgress([&](SealStage stage, u64 done, u64 total) {
        const char *label = "";
        switch (stage) {
        case SealStage::Sort: label = "按时间排序"; break;
        case SealStage::Blocks: label = "写入时间块"; break;
        case SealStage::Index: label = "生成传感器和全局索引"; break;
        case SealStage::CheckIndex: label = "核验文件结构与索引"; break;
        case SealStage::Decode: label = "校验 CRC 与逐帧解码"; break;
        case SealStage::Publish: label = "提交已校验文件"; break;
        }
        progress(label, done, total);
    });
}
struct Stream {
    const Topic *topic;
    Json cfg;
    unsigned slot;
    u64 index = 0, written = 0;
    bool jxl = false, rotateImu = false;
    u64 compressed = 0, rawBytes = 0, storedBytes = 0;
    LivoxBasis basis = LivoxBasis::Original;
    LivoxCheck timing;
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
             Progress progress, const std::set<string> &frdToFlu, const AnalysisIndex *index,
             const LivoxBases &livox) try {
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
    for (const auto &item : livox)
        valid(wanted.count(item.first), "未选中 Livox 通道 " + item.first);
    std::set<string> clocks;
    for (auto &c : enabled)
        clocks.insert(c.at("clock_id").get<string>());
    valid(clocks.size() == 1, "multiple clocks: split jobs or select common record time");
    std::optional<ns> low, high, origin;
    std::map<const Topic *, vector<ns>> localTimes;
    std::map<const Topic *, const vector<ns> *> stamps;
    auto includes = [&](ns stamp) { return (!low || stamp >= *low) && (!high || stamp < *high); };
    if (!range.is_null()) {
        valid(range.is_object() && range.at("mode") == "relative_ns", "range mode");
        for (auto &it : range.items())
            valid(it.key() == "mode" || it.key() == "start" || it.key() == "end_exclusive" ||
                      it.key() == "origin_ns",
                  "unknown range key");
        if (range.contains("origin_ns"))
            origin = integer(range.at("origin_ns"));
        // The workbench keeps timestamps in original row order. Only use the
        // snapshot if the mapped stream, time source and clock still agree.
        ns earliest = INT64_MAX;
        struct Track {
            const Topic *topic;
            vector<ns> *times;
            string source, stage;
        };
        vector<Track> tracks;
        using Cursor = std::tuple<unsigned, u64, size_t>;
        std::priority_queue<Cursor, vector<Cursor>, std::greater<Cursor>> queue;
        auto enqueue = [&](size_t k) {
            auto &tr = tracks[k];
            if (tr.times->size() < tr.topic->rows.size()) {
                auto &loc = tr.topic->rows[tr.times->size()];
                queue.emplace(loc.volume, loc.offset, k);
            }
        };
        u64 needed = 0;
        for (auto &c : enabled) {
            if (origin && !wanted.count(c.at("id").get<string>()))
                continue;
            const auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
            if (index) {
                auto it = index->stamps.find(t.key);
                if (it != index->stamps.end() && it->second.size() == t.rows.size() &&
                    std::any_of(index->channels.begin(), index->channels.end(), [&](const Json &cfg) {
                        return cfg.at("stream_key") == t.key && cfg.at("time_source") == c.at("time_source") &&
                               cfg.at("clock_id") == c.at("clock_id");
                    })) {
                    stamps[&t] = &it->second;
                    if (!origin && !it->second.empty())
                        earliest = std::min(earliest, *std::min_element(it->second.begin(), it->second.end()));
                    continue;
                }
            }
            auto &times = localTimes[&t];
            times.reserve(t.rows.size());
            stamps[&t] = &times;
            tracks.push_back({&t, &times, c.at("time_source"),
                              "时间索引 · " + c.at("id").get<string>()});
            needed += t.rows.size();
            enqueue(tracks.size() - 1);
        }
        // Without a snapshot, walk selected streams together so a shared
        // compressed bag chunk is inflated just once for the timestamp pass.
        u64 done = 0;
        while (!queue.empty()) {
            checkpoint(s.cancel);

            auto k = std::get<2>(queue.top());
            queue.pop();
            auto &tr = tracks[k];
            auto i = tr.times->size();
            if (progress && (!i || done % 512 == 0))
                progress(tr.stage, done, needed);
            ++done;
            auto &t = *tr.topic;
            auto &loc = t.rows[i];
            ns ts;
            if (t.encoding == "file" || tr.source == "record") {
                valid(t.encoding != "file" || t.kind == Kind::Imu || loc.offset,
                      "文件无明确时间，需确认时间来源");
                ts = loc.record;
            } else if (tr.source == "header" && loc.rosHeader != INT64_MIN)
                ts = loc.rosHeader;
            else
                ts = rosTime(s, t, i, tr.source == "timebase");
            tr.times->push_back(ts);
            earliest = std::min(earliest, ts);
            enqueue(k);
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
        auto basis = LivoxBasis::Original;
        if (auto it = livox.find(id); it != livox.end()) {
            valid(t.kind == Kind::Livox, "不是 Livox 通道 " + id);
            basis = it->second;
            markBasis(meta, basis);
        }
        bool rotateImu = frdToFlu.count(id) != 0;
        if (rotateImu)
            markFluAxes(meta);
        if (t.orbvi)
            meta["camera_id"] = t.camera;
        bool trial = t.kind == Kind::Image && preset != "original";
        if (origin)
            meta["origin_ns"] = to_string(*origin);
        streams.push_back({&t, c, writer.add(id, trial ? Kind::Jxl : t.kind, std::move(meta))});
        streams.back().basis = basis;
        streams.back().jxl = trial;
        streams.back().rotateImu = rotateImu;
    }
    valid(wanted.empty(), "unknown or disabled channel");
    const int level = preset == "original" ? 0 : config.at("cloud").at("level").get<int>();
    auto append = [&](Stream &st, u64 row, const Frame &f, u64 original, bool shuffled) {
        const auto &t = *st.topic;
        writer.append(st.slot,
                      {row, f.time, f.header,
                       t.encoding == "file" ? std::optional<ns>{}
                                            : std::optional<ns>{t.rows[row].record},
                       f.base},
                      f.data.data(), f.data.size(), f.layout, shuffled);
        st.compressed += shuffled || st.jxl;
        st.rawBytes += original;
        st.storedBytes += f.data.size();
        st.low = std::min(st.low.value_or(f.time), f.time);
        st.high = std::max(st.high.value_or(f.time), f.time);
        ++st.written;
    };

    // Only detached frame data is sent to codecs. Source and Writer remain
    // single-owner. Retire in submission order, including on timestamp reversals.
    struct Packed {
        Frame frame;
        bool shuffled = false;
        string error;
    };
    struct Pending {
        Stream *stream;
        u64 row, bytes;
        std::future<Packed> work;
    };
    const unsigned workers = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
    constexpr u64 maxQueued = 64ull << 20;
    std::deque<Pending> pending;
    u64 queued = 0;
    auto commit = [&] {
        checkpoint(s.cancel);
        auto &item = pending.front();
        auto &st = *item.stream;
        auto packed = item.work.get();
        if (st.fallback.empty()) {
            if (!packed.error.empty())
                st.fallback = to_string(item.row) + " " + packed.error;
            else
                append(st, item.row, packed.frame, item.bytes, packed.shuffled);
        }
        queued -= item.bytes;
        pending.pop_front();
    };
    auto encode = [&](Stream &st, u64 row, Frame f) {
        auto bytes = f.data.size();
        while (!pending.empty() && (pending.size() >= workers || queued + bytes > maxQueued))
            commit();
        if (!st.fallback.empty())
            return;
        auto job = [frame = std::move(f), jxl = st.jxl, distance, level]() mutable {
            Packed packed;
            if (jxl) {
                try {
                    auto result = encodeImage(frame, distance);
                    frame.data = std::move(result.data);
                    frame.layout = std::move(result.layout);
                } catch (const Error &e) {
                    if (e.code == 6)
                        throw;
                    packed.error = e.what();
                    return packed;
                }
            } else
                packed.shuffled = encodeCloud(frame, level);
            packed.frame = std::move(frame);
            return packed;
        };
        auto policy = workers == 1 || bytes > maxQueued ? std::launch::deferred
                                                       : std::launch::async | std::launch::deferred;
        pending.push_back({&st, row, bytes, std::async(policy, std::move(job))});
        queued += bytes;
        if (bytes > maxQueued)
            commit();
    };

    auto later = [](const Stream *a, const Stream *b) { return a->key() > b->key(); };
    std::priority_queue<Stream *, vector<Stream *>, decltype(later)> queue(later);
    u64 rows = 0;
    for (auto &st : streams) {
        rows += st.topic->rows.size();
        queue.push(&st);
    }
    auto scan = [&](const string &stage) {
        u64 scanned = 0;
        while (!queue.empty()) {
            checkpoint(s.cancel);
            auto &st = *queue.top();
            queue.pop();
            auto &t = *st.topic;
            auto row = st.index++;
            if (st.index < t.rows.size())
                queue.push(&st);
            if (progress && scanned % 64 == 0)
                progress(stage, scanned, rows);
            ++scanned;
            if ((st.jxl && !st.fallback.empty()) || (low && !includes(stamps.at(&t)->at(row))))
                continue;
            auto f = decode(s, t, row, st.cfg);
            require(!low || f.time == stamps.at(&t)->at(row),
                    "source timestamp changed during conversion");
            valid(f.timed, "文件无明确时间，需确认时间来源");
            if (t.kind == Kind::Livox) {
                st.timing.observe(row, f.time, f.header, f.base.value());
                if (st.basis == LivoxBasis::Header)
                    f.base = exportBase(st.basis, st.cfg.at("id"), row, f.header, *f.base, f.layout);
            }
            if (st.rotateImu) {
                rotateImuFrdToFlu(f.data);
                rotateImuLayout(f.layout);
            }
            if (st.jxl || (level && (t.kind == Kind::Livox || t.kind == Kind::PointCloud2)))
                encode(st, row, std::move(f));
            else
                append(st, row, f, f.data.size(), false);
        }
        while (!pending.empty())
            commit();
    };
    scan("转换记录");
    // The writer's private channel spool is the trial. Reuse it on success.
    // Only reread image streams which must retain their original payloads.
    rows = 0;
    for (auto &st : streams) {
        if (!st.jxl)
            continue;
        if (st.fallback.empty() && (!st.rawBytes || (!distance && st.storedBytes >= st.rawBytes)))
            st.fallback = st.rawBytes ? "no channel size benefit" : "no selected frames";
        writer.resolveImageTrial(st.slot, st.fallback, distance);
        if (!st.fallback.empty()) {
            st.jxl = false;
            st.index = st.written = st.compressed = st.rawBytes = st.storedBytes = 0;
            st.low.reset();
            st.high.reset();
            queue.push(&st);
            rows += st.topic->rows.size();
        }
    }
    if (!queue.empty())
        scan("保留原图");
    valid(std::any_of(streams.begin(), streams.end(), [](auto &st) { return st.written != 0; }),
          "empty selection");
    auto total = seal(writer, progress);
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
             {"indexed_times", low.has_value() && !localTimes.count(st.topic)},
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
        if (st.topic->kind == Kind::Livox)
            report["channels"].back()["livox_time"] = st.timing.report(st.basis);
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
          Cancel stop, Progress progress, ChunkLimits limits, const std::set<string> &frdToFlu,
          const LivoxBases &livox) {
    auto start = std::chrono::steady_clock::now();
    valid(!ids.empty(), "no selection");
    std::set<string> wanted(ids.begin(), ids.end());
    valid(wanted.size() == ids.size(), "duplicate channel");
    for (const auto &id : frdToFlu)
        valid(wanted.count(id), "未选中 IMU 通道 " + id);
    for (const auto &item : livox)
        valid(wanted.count(item.first), "未选中 Livox 通道 " + item.first);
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
            LivoxCheck timing;
            auto basis = LivoxBasis::Original;
            if (c.kind == Kind::Livox)
                basis = storedBasis(c.meta);
            if (auto it = livox.find(c.id); it != livox.end()) {
                valid(c.kind == Kind::Livox, "不是 Livox 通道 " + c.id);
                basis = it->second;
                markBasis(meta, basis);
            }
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
            string stage = (rotateImu ? "转换 IMU · " : "选择记录 · ") + c.id;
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
                } else if (c.kind == Kind::Livox) {
                    auto layout = r.layout();
                    auto original = originalBase(r, layout);
                    timing.observe(r.ordinal, r.t, r.header_ns, original);
                    auto base = exportBase(basis, c.id, r.ordinal, r.header_ns, original, layout);
                    w.linkStored(slot, db, i, layout, base);
                } else
                    w.linkStored(slot, db, i, r.layout());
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
            if (c.kind == Kind::Livox)
                channels.back()["livox_time"] = timing.report(basis);
            if (rotateImu)
                markFluAxes(channels.back());
        }
    valid(wanted.empty() && kept, "unknown channels or empty range");
    auto count = seal(w, progress);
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
