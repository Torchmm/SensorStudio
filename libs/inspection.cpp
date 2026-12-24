#include "export.hpp"
#include "codecs.hpp"
#include "compare_bench.hpp"
#include <random>
namespace studio {
namespace {
struct Window {
    std::optional<ns> base;
    u64 start = 0, end = UINT64_MAX;
    explicit Window(const Json &r) {
        if (r.is_null())
            return;
        auto a = integer(r.at("start"));
        valid(a >= 0, "negative range");
        start = a;
        if (r.contains("end_exclusive")) {
            auto b = integer(r.at("end_exclusive"));
            valid(b > a, "invalid range");
            end = b;
        }
        if (r.contains("origin_ns"))
            base = integer(r.at("origin_ns"));
    }
    bool contains(ns t) const {
        return !base || (t >= *base && u64(t) - *base >= start && u64(t) - *base < end);
    }
};
ns at(Source &s, const Topic &t, u64 row, const Json &cfg) {
    checkpoint(s.cancel);
    if (s.sbin)
        return s.sbin->at(t.name, row).t;
    if (t.encoding == "file") {
        valid(t.kind == Kind::Imu || t.rows[row].offset, "missing time");
        return t.rows[row].record;
    }
    if (cfg.value("time_source", "") == "record")
        return t.rows[row].record;
    if (t.encoding == "ros1" && t.rows[row].rosHeader != INT64_MIN &&
        cfg.value("time_source", "header") == "header")
        return t.rows[row].rosHeader;
    if (t.encoding == "cdr" || t.encoding == "ros1")
        return rosTime(s, t, row, cfg.value("time_source", "header") == "timebase");
    auto f = decode(s, t, row, cfg);
    valid(f.timed, "missing time");
    return f.time;
}
} // namespace
Json estimate(Source &s, const Json &map, const Json &policy, const Json &range, unsigned samples,
              const AnalysisIndex *index, Progress progress) {
    valid(samples > 0 && samples <= 4096, "sample count");
    auto channels = validate(s, map.contains("channels") ? map : suggestion(s)).at("channels");
    Window w(range);
    // A workbench index is in source-row order. Only reuse it for a matching
    // time basis and stream. Subsetting an export must not shift its origin.
    std::map<string, const vector<ns> *> times;
    if (index && !index->stamps.empty()) {
        for (const auto &cfg : index->channels) {
            auto key = cfg.at("stream_key").get<string>();
            auto data = index->stamps.find(key);
            if (data != index->stamps.end())
                for (const auto &c : channels)
                    if (c.at("stream_key") == key && c.at("time_source") == cfg.at("time_source") &&
                        c.at("clock_id") == cfg.at("clock_id"))
                        times[key] = &data->second;
        }
        if (!range.is_null() && !w.base && times.size() == channels.size())
            w.base = index->origin;
    }
    std::set<string> clocks;
    ns origin = INT64_MAX;
    for (auto &c : channels) {
        clocks.insert(c.at("clock_id"));
        if (!range.is_null() && !w.base) {
            auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
            for (u64 i = 0; i < t.rows.size(); i++)
                origin = std::min(origin, at(s, t, i, c));
        }
    }
    if (!range.is_null() && !w.base)
        w.base = origin;
    valid(clocks.size() == 1, "require common clock");
    u64 payload = 0, records = 0;
    struct Sample {
        ns stamp;
        const string *id;
        u64 bytes;
    };
    vector<Sample> sizes;
    ns lo = INT64_MAX, hi = INT64_MIN;
    auto cfg = policy.contains("preset") ? policy : profile("original");
    bool compress = !s.sbin && cfg.at("preset") != "original";
    int distance = cfg["image"]["distance"].is_null() ? 0 : cfg["image"]["distance"].get<int>();
    Json report = {{"channels", Json::array()},
                   {"scope", "payload + record indexes + estimated chunk table, excludes file headers, metadata, directory and alignment"},
                   {"policy", s.sbin ? Json("stored copy") : cfg}};
    for (auto &c : channels) {
        auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
        vector<u64> rows;
        const auto &id = c.at("id").get_ref<const string &>();
        auto startRow = sizes.size();
        const auto *stamps = times[t.key];
        valid(!stamps || stamps->size() == t.rows.size(), "timestamp index size");
        auto stage = "统计记录与字节 · " + id;
        u64 decoded = 0;
        u64 bytes = 0, raw = 0, packed = 0;
        for (u64 i = 0; i < t.rows.size(); i++) {
            if (!(i % 1024)) {
                checkpoint(s.cancel);
                if (progress)
                    progress(stage, i, t.rows.size());
            }
            auto stamp = stamps ? (*stamps)[i] : at(s, t, i, c);
            if (!w.contains(stamp))
                continue;
            lo = std::min(lo, stamp);
            hi = std::max(hi, stamp);
            rows.push_back(i);
            u64 size = 56;
            if (s.sbin)
                size = s.sbin->at(t.name, i).storedSize();
            else if (t.kind != Kind::Imu) {
                size = s.payloadSize(t, i);
                if (size == UINT32_MAX) {
                    ++decoded;
                    size = decode(s, t, i, c).data.size();
                }
            }
            sizes.push_back({stamp, &id, size});
            bytes += size;
        }
        string reason;
        unsigned done = 0;
        if (compress && t.kind != Kind::Imu) {
            auto n = std::min<u64>(samples, rows.size());
            for (u64 j = 0; j < n; j++) {
                checkpoint(s.cancel);
                if (progress)
                    progress("抽样试压 · " + id, j, n);
                auto f = decode(s, t, rows[(2 * j + 1) * rows.size() / (2 * n)], c);
                raw += f.data.size();
                try {
                    if (t.kind == Kind::Image)
                        packed += encodeImage(f, distance).data.size();
                    else {
                        encodeCloud(f, cfg["cloud"]["level"]);
                        packed += f.data.size();
                    }
                    ++done;
                } catch (const Error &e) {
                    if (e.code == 6)
                        throw;
                    reason = e.what();
                    break;
                }
            }
        }
        u64 predicted = bytes;
        if (reason.empty() && raw && (packed < raw || (distance && t.kind == Kind::Image)))
            predicted = u64(double(bytes) * packed / raw + .5);
        else if (done && reason.empty())
            reason = "no saving";
        if (bytes && predicted != bytes)
            for (auto i = startRow; i < sizes.size(); ++i)
                sizes[i].bytes = u64(double(sizes[i].bytes) * predicted / bytes + .5);
        payload += predicted;
        records += rows.size();
        report["channels"].push_back({{"id", c.at("id")},
                                      {"records", rows.size()},
                                      {"indexed_times", bool(stamps)},
                                      {"size_decodes", decoded},
                                      {"baseline_bytes", to_string(bytes)},
                                      {"payload_bytes", to_string(predicted)},
                                      {"samples", done},
                                      {"sample_bytes", to_string(raw)},
                                      {"encoded_bytes", to_string(packed)},
                                      {"fallback", reason}});
    }
    valid(records > 0, "empty selection");
    // Stable ties keep ordinal order even for duplicate sensor timestamps.
    checkpoint(s.cancel);
    if (progress)
        progress("核算时间块和索引", 0, 0);
    std::stable_sort(sizes.begin(), sizes.end(), [](const Sample &a, const Sample &b) {
        return std::tie(a.stamp, *a.id) < std::tie(b.stamp, *b.id);
    });
    ChunkLimits limits;
    ns first = 0;
    u64 used = 0, chunks = 0;
    for (const auto &sample : sizes) {
        if (!chunks || limits.split(first, sample.stamp, used, sample.bytes)) {
            first = sample.stamp;
            ++chunks;
            used = 0;
        }
        used += sample.bytes;
    }
    auto table = ChunkLimits::tableBytes(chunks);
    report["estimated_chunks"] = chunks;
    report["chunk_table_bytes"] = to_string(table);
    report["payload_bytes"] = to_string(payload);
    report["index_bytes"] = to_string(records * 112);
    report["total_bytes"] = to_string(payload + records * 112 + table);
    report["duration_ns"] = to_string(u64(hi) - lo);
    report["gb_per_hour"] =
        hi > lo ? Json(3600. * (payload + 112. * records + table) / double(u64(hi) - lo)) : Json(nullptr);
    return report;
}
void saveVariant(Source &s, const Topic &t, u64 row, int d, const Path &file) {
    valid(t.kind == Kind::Image && row < t.rows.size() && d >= -1 && d <= 3, "image row/distance");
    auto f = decode(s, t, row, Json::object());
    if (d >= 0)
        f.data = encodeImage(f, d).data;
    checkpoint(s.cancel);
    valid(!fs::exists(file), "file exists");
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char *>(f.data.data()), f.data.size());
    out.close();
    if (!out)
        throw Error(5, "image", "write failed");
}
void saveComparison(const Json &report, const Path &file) {
    valid(!fs::exists(file), "file exists");
    std::ofstream out(file);
    out << "row,ordinal,source_bytes,distance,bytes,ratio,encode_verify_ms,decode_ms,psnr_db,psnr_"
           "infinite,ssim,orb,unavailable,jpeg_restore_ms,pixel_decode_ms,selection,mean_luma,"
           "gradient,noise_proxy,frame_difference,four_worker_fps,random_source_fetch_p95_ms,random_memory_decode_p95_ms,process_peak_mib\n";
    auto frame = [&](const Json &f) {
        for (auto &v : f.at("trials")) {
            out << f.value("row", "") << ',' << f.value("ordinal", "") << ','
                << f.at("source_bytes").get<string>();
            for (auto k : {"distance", "bytes", "ratio", "encode_verify_ms", "decode_ms", "psnr_db",
                           "psnr_infinite", "ssim", "orb", "unavailable", "jpeg_restore_ms",
                           "pixel_decode_ms"}) {
                out << ',';
                if (!v.contains(k) || v[k].is_null())
                    continue;
                auto str = v[k].is_string() ? v[k].get<string>() : v[k].dump();
                out << '"';
                for (char c : str) {
                    if (c == '"')
                        out << '"';
                    out << c;
                }
                out << '"';
            }
            for (auto k :
                 {"selection", "mean_luma", "gradient", "noise_proxy", "frame_difference"}) {
                out << ',';
                if (f.contains(k) && !f[k].is_null())
                    out << f[k].dump();
            }
            for (auto key:{"four_worker_fps","random_source_fetch_p95_ms","random_memory_decode_p95_ms","process_peak_mib"}) {
                out << ',';
                if (report.contains("summary"))
                    for (auto &tier:report.at("summary"))
                        if (tier.at("distance")==v.at("distance") && tier.contains(key))
                            out << tier.at(key).dump();
            }
            out << '\n';
        }
    };
    if (report.contains("frames"))
        for (auto &f : report.at("frames"))
            frame(f);
    else
        frame(report);
    out.close();
    if (!out)
        throw Error(5, "csv", "write failed");
}
namespace {
// Scores rank this interval only. Inter-frame difference also responds to lighting
// changes, and the spatial residual can include fine texture.
struct SceneProbe {
    double light = 0, texture = 0, residual = 0, change = -1;
    unsigned width = 0, height = 0;
    Buffer gray;
};
SceneProbe probeFrame(const Frame &f) {
    auto im = decodeImage(borrow(f.data), f.layout);
    SceneProbe a;
    a.width = im.width;
    a.height = im.height;
    bool rgb = im.encoding == "rgb8", bgr = im.encoding == "bgr8";
    bool wide = im.encoding.find("16") != string::npos;
    bool be = f.layout.value("big_endian", false);
    auto gray = [&](unsigned x, unsigned y) -> int {
        auto p = im.pixels.data() + size_t(y) * im.stride;
        if (rgb || bgr) {
            p += 3 * x;
            return (299 * p[bgr ? 2 : 0] + 587 * p[1] + 114 * p[rgb ? 2 : 0] + 500) / 1000;
        }
        return wide ? p[2 * x + !be] : p[x];
    };
    for (unsigned y = 0; y < im.height; y += (im.height + 71) / 72)
        for (unsigned x = 0; x < im.width; x += (im.width + 127) / 128) {
            int c = gray(x, y);
            a.light += c;
            a.gray.push_back(Byte(c));
            unsigned l = x ? x - 1 : x, r = std::min(x + 1, im.width - 1);
            unsigned u = y ? y - 1 : y, d = std::min(y + 1, im.height - 1);
            a.texture += std::abs(gray(l, y) - gray(r, y)) + std::abs(gray(x, u) - gray(x, d));
            a.residual += std::abs(4 * c - gray(l, y) - gray(r, y) - gray(x, u) - gray(x, d));
        }
    require(!a.gray.empty(), "empty probe frame");
    a.light /= a.gray.size();
    a.texture /= 2. * a.gray.size();
    a.residual /= 4. * a.gray.size();
    return a;
}

using Choices = std::map<u64, Json>;
Choices selectFrames(Source &s, const Topic &t, const vector<u64> &eligible, unsigned n, ns seed,
                     const Json &cfg, bool scenes, Json &result) {
    std::mt19937_64 rng(seed);
    auto draw = [&](u64 total, u64 count) {
        std::set<u64> positions;
        for (u64 i = total - count; i < total; ++i)
            if (!positions.insert(rng() % (i + 1)).second)
                positions.insert(i);
        return positions;
    };
    Choices selected;
    if (scenes) {
        auto positions =
            draw(eligible.size(),
                 std::min<u64>(eligible.size(), std::min<u64>(128, std::max<u64>(24, n * 4))));
        result["probed"] = positions.size();
        std::map<u64, SceneProbe> candidates;
        SceneProbe previous;
        u64 prev = UINT64_MAX;
        for (auto i : positions) {
            checkpoint(s.cancel);
            auto row = eligible[i];
            if (i && eligible[i - 1] + 1 == row && prev != row - 1)
                previous = probeFrame(decode(s, t, row - 1, cfg));
            auto a = probeFrame(decode(s, t, row, cfg));
            if (i && eligible[i - 1] + 1 == row && previous.width == a.width &&
                previous.height == a.height) {
                a.change = 0;
                for (size_t k = 0; k < a.gray.size(); ++k)
                    a.change += std::abs(int(a.gray[k]) - previous.gray[k]);
                a.change /= a.gray.size();
            }
            previous = a;
            prev = row;
            Buffer().swap(a.gray);
            candidates.emplace(row, std::move(a));
        }
        auto pick = [&](const char *name, double SceneProbe::*metric, int sign) {
            if (selected.size() == n)
                return;
            auto best = candidates.end();
            double score = -1.e30;
            for (auto it = candidates.begin(); it != candidates.end(); ++it) {
                double value = it->second.*metric;
                if (value >= 0 && value * sign > score) {
                    score = value * sign;
                    best = it;
                }
            }
            if (best == candidates.end())
                return;
            auto &a = best->second;
            selected[best->first] = {
                {"selection", name},
                {"mean_luma", a.light},
                {"gradient", a.texture},
                {"noise_proxy", a.residual},
                {"frame_difference", a.change < 0 ? Json(nullptr) : Json(a.change)}};
            candidates.erase(best);
        };
        pick("high_change", &SceneProbe::change, 1);
        pick("low_change", &SceneProbe::change, -1);
        pick("dark", &SceneProbe::light, -1);
        pick("low_texture", &SceneProbe::texture, -1);
        pick("high_residual", &SceneProbe::residual, 1);
    }
    auto extra = draw(eligible.size() - selected.size(), n - selected.size());
    size_t index = 0;
    for (auto row : eligible) {
        if (selected.size() == n)
            break;
        if (!selected.count(row) && extra.count(index++))
            selected[row] = {{"selection", "random"}};
    }
    return selected;
}
} // namespace
Json sampleCompare(Source &s, const Topic &t, unsigned n, ns seed, Json range, Json cfg,
                   bool scenes, Progress progress, const vector<int> &distances, bool benchmark) {
    valid(t.kind == Kind::Image && n > 0 && n <= 4096, "invalid sample count or topic");
    Window w(range);
    vector<u64> eligible;
    if (!range.is_null() && !w.base) {
        ns low = INT64_MAX;
        for (u64 i = 0; i < t.rows.size(); ++i)
            low = std::min(low, at(s, t, i, cfg));
        w.base = low;
    }
    for (u64 i = 0; i < t.rows.size(); ++i)
        if (!w.base || w.contains(at(s, t, i, cfg)))
            eligible.push_back(i);
    valid(n <= eligible.size(), "sample size exceeds eligible rows");
    Json result;

    auto trial = [&](u64 i) {
        auto f = decode(s, t, i, cfg);
        auto item = compare(f, distances, s.cancel);
        item["row"] = to_string(i);
        item["ordinal"] = to_string(s.sbin ? s.sbin->at(t.name, i).ordinal : i);
        return item;
    };
    result = {{"seed", to_string(seed)},
              {"topic", t.name},
              {"frames", Json::array()},
              {"sampling", scenes ? "scene_proxies" : "random"},
              {"eligible", eligible.size()}};
    auto choices = selectFrames(s, t, eligible, n, seed, cfg, scenes, result);
    for (auto &choice : choices) {
        if (progress)
            progress("四档试压", result.at("frames").size(), n);
        auto f = trial(choice.first);
        f.update(choice.second);
        result["frames"].push_back(std::move(f));
    }
    for (size_t d = 0; d < distances.size(); d++) {
        vector<double> enc, dec, restore, pixels;
        u64 before = 0, after = 0;
        for (auto &item : result["frames"]) {
            auto &variant = item["trials"][d];
            if (!variant.contains("bytes"))
                continue;
            before += std::stoull(item["source_bytes"].get<string>());
            after += std::stoull(variant["bytes"].get<string>());
            enc.push_back(variant.at("encode_verify_ms"));
            dec.push_back(variant.at("decode_ms"));
            pixels.push_back(variant.at("pixel_decode_ms"));
            if (variant.contains("jpeg_restore_ms"))
                restore.push_back(variant.at("jpeg_restore_ms"));
        }
        Json summary = {{"distance", distances[d]}, {"successful", enc.size()}};
        if (!enc.empty()) {
            std::sort(enc.begin(), enc.end());
            std::sort(dec.begin(), dec.end());
            std::sort(pixels.begin(), pixels.end());
            std::sort(restore.begin(), restore.end());
            summary["jpeg_restored"] = restore.size();
            for (unsigned p : {50, 95}) {
                auto i = (p * enc.size() + 99) / 100 - 1;
                summary["encode_verify_ms_p" + to_string(p)] = enc[i];
                summary["decode_ms_p" + to_string(p)] = dec[i];
                summary["pixel_decode_ms_p" + to_string(p)] = pixels[i];
                if (!restore.empty())
                    summary["jpeg_restore_ms_p" + to_string(p)] =
                        restore[(p * restore.size() + 99) / 100 - 1];
            }
            summary["source_bytes"] = to_string(before);
            summary["bytes"] = to_string(after);
            summary["saving_pct"] = 100. * (1. - double(after) / before);
        }
        if (benchmark)
            benchmarkTier(s,t,cfg,result.at("frames"),distances[d],seed,summary,progress);
        result["summary"].push_back(summary);
    }
    if (benchmark)
        result["benchmark"]={{"logical_cpus",std::thread::hardware_concurrency()},
            {"jxl_encoder_version",JxlEncoderVersion()},{"cache","warm input; OS cache uncontrolled"},
            {"scope","same stream, max four parallel frame encode+verify, thread startup included"},
            {"read","random source fetch and shuffled in-memory JXL decode timed separately"},
            {"memory","process lifetime high-water mark after each tier"}};
    result["range"] = range;
    return result;
}
} // namespace studio
