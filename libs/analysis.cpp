#include "analysis.hpp"
#include <charconv>
#include <slambin/orbvi.hpp>
#include "export.hpp"
#include "points.hpp"
#include "codecs.hpp"
#include <cmath>
#include <iomanip>
namespace studio {
namespace {
struct Moments {
    u64 n = 0, invalid = 0;
    double mean = 0, m2 = 0, min = 0, max = 0, rms = 0;
    double squares = 0;
    bool extreme = false;
    void add(double x) {
        if (!std::isfinite(x)) {
            ++invalid;
            return;
        }
        if (!n)
            min = max = x;
        min = std::min(min, x);
        max = std::max(max, x);
        auto diff = x - mean;
        mean += diff / double(++n);
        m2 += diff * (x - mean);
        // The stable recurrence above already supplies the second moment.
        // Track extreme values separately to keep RMS finite when m2 overflows.
        if (std::abs(x) > 1e140 || extreme) {
            if (!extreme)
                rms = std::sqrt(squares);
            extreme = true;
            rms = std::hypot(rms, x);
        } else
            squares += x * x;
    }
    double sd() const { return std::sqrt(std::max(0., m2 / n)); }
    Json json() const {
        if (!n)
            return {{"count", 0}, {"invalid", invalid}, {"mean", nullptr}};
        return {{"count", n},
                {"invalid", invalid},
                {"min", min},
                {"max", max},
                {"mean", mean},
                {"stddev", sd()},
                {"rms", (extreme ? rms : std::sqrt(squares)) / std::sqrt(double(n))}};
    }
};
// Integer image samples have bounded sums and sums of squares per frame.
// Center before converting the variance to double to retain low contrast.
struct PixelStats {
    int64_t sum = 0, squares = 0, n = 0;
    int lo = INT_MAX, hi = INT_MIN;
    void add(int x) {
        ++n;
        sum += x;
        squares += int64_t(x) * x;
        lo = std::min(lo, x);
        hi = std::max(hi, x);
    }
    double mean() const { return double(sum) / n; }
    double m2() const {
        auto mid = sum / n, rem = sum % n;
        return std::max(0., double(squares - mid * (sum + rem)) - double(rem) * rem / n);
    }
    void merge(Moments &dst) const {
        if (!n)
            return;
        dst.min = dst.n ? std::min(dst.min, double(lo)) : lo;
        dst.max = dst.n ? std::max(dst.max, double(hi)) : hi;
        double delta = mean() - dst.mean;
        dst.m2 += m2() + delta * delta * dst.n * n / (dst.n + n);
        dst.mean += delta * n / (dst.n + n);
        dst.n += n;
        dst.squares += double(squares);
    }
};
struct GroupStats {
    std::optional<u64> sequence;
    Json session;
    u64 gaps = 0, repeats = 0, backwards = 0, sessions = 0, invalidExposure = 0;
    u64 unmapped = 0, absolute = 0, maxRaw = 0, maxSync = 0;
    std::map<unsigned, u64> syncStates;
    static u64 number(const Json &v) {
        const auto &s = v.get_ref<const string &>();
        u64 result = 0;
        auto end = s.data() + s.size();
        auto parsed = std::from_chars(s.data(), end, result);
        require(parsed.ec == std::errc() && parsed.ptr == end, "ORBVI uint64");
        return result;
    }
    static u64 spread(const Json &values) {
        require(values.is_array() && values.size() == 4, "ORBVI timestamps");
        u64 lo = UINT64_MAX, hi = 0;
        for (auto &v : values) {
            u64 t = number(v);
            lo = std::min(lo, t);
            hi = std::max(hi, t);
        }
        return hi - lo;
    }
    void observe(const Json &layout, Json &frame, vector<string> &flags) {
        auto &m = layout.at("orbvi");
        auto id = layout.at("camera_id").get<unsigned>();
        require(id < 4, "ORBVI camera id");
        auto next = number(m.at("group_sequence"));
        Json identity = Json::array({m.at("boot_id"), m.at("session_id")});
        if (sequence) {
            if (identity != session) {
                ++sessions;
                flags.push_back("orbvi_session_change");
            } else if (next == *sequence) {
                ++repeats;
                flags.push_back("orbvi_duplicate_group");
            } else if (next < *sequence) {
                ++backwards;
                flags.push_back("orbvi_group_backward");
            } else if (next - *sequence > 1) {
                ++gaps;
                frame["sequence_gap"] = to_string(next - *sequence - 1);
                flags.push_back("orbvi_group_gap");
            }
        }
        session = std::move(identity);
        sequence = next;
        auto raw = spread(m.at("raw_timestamp_ns"));
        auto sync = spread(m.at("synchronized_timestamp_ns"));
        maxRaw = std::max(maxRaw, raw);
        maxSync = std::max(maxSync, sync);
        ++syncStates[m.at("sync_state").get<unsigned>()];
        unmapped += !m.at("sensor_time_mapping_valid").get<bool>();
        absolute += m.at("absolute_time_valid").get<bool>();
        bool exposure = m.at("exposure_duration_valid").at(id).get<bool>();
        invalidExposure += !exposure;
        frame["group_sequence"] = m.at("group_sequence");
        frame["raw_spread_ns"] = to_string(raw);
        frame["synchronized_spread_ns"] = to_string(sync);
        frame["sync_state"] = m.at("sync_state");
        frame["exposure_us"] = exposure ? m.at("exposure_duration_us").at(id) : Json(nullptr);
    }
    Json report() const {
        Json j = {{"sequence_gaps", gaps}, {"duplicates", repeats}, {"backwards", backwards},
                  {"session_changes", sessions}, {"invalid_exposure", invalidExposure},
                  {"invalid_mapping", unmapped}, {"absolute_time_valid", absolute},
                  {"max_raw_spread_ns", to_string(maxRaw)}, {"max_synchronized_spread_ns", to_string(maxSync)}};
        for (auto &entry : syncStates)
            j["sync_states"][to_string(entry.first)] = entry.second;
        return j;
    }
};

struct Sensors {
    std::map<string, Moments> fields;
    u64 points = 0, bad = 0, zero = 0, nonfinite = 0, empty = 0, black = 0, white = 0;
    std::array<u64, 256> hist{};
    std::array<u64, 7> bins{};
    std::map<string, u64> lines;
    Buffer prevData, prevPixels;
    string prevEncoding;
    unsigned prevWidth = 0, prevHeight = 0;
    std::array<double, 6> lastAxis{};
    std::array<unsigned, 6> runs{};
    std::map<string, std::map<int, u64>> distribution;
    u64 timedPoints = 0, priorPoints = 0, grayN = 0;
    vector<string> flags;
    Json frames = Json::array();
    void imu(const Frame &f) {
        static const char *names[] = {"ax", "ay", "az", "gx", "gy", "gz"};
        double v[6];
        require(f.data.size() == 56, "IMU layout");
        for (int k = 0; k < 6; k++) {
            u64 bits = 0;
            for (int j = 0; j < 8; j++)
                bits |= u64(f.data[8 + k * 8 + j]) << (j * 8);
            std::memcpy(v + k, &bits, 8);
            fields[names[k]].add(v[k]);
            if (!std::isfinite(v[k]))
                flags.push_back(string("nonfinite:") + names[k]);
            runs[k] = (v[k] == lastAxis[k] ? runs[k] + 1 : 1);
            lastAxis[k] = v[k];
            if (runs[k] == 32)
                flags.push_back(string("constant_32:") + names[k]);
        }
        fields["accel_norm"].add(std::hypot(v[0], v[1], v[2]));
        fields["gyro_norm"].add(std::hypot(v[3], v[4], v[5]));
    }
    void camera(Frame &f, u64 ord) {
        auto im = decodeImage(borrow(f.data), f.layout);
        PixelStats gray, lap, red, green, blue;
        bool rgb = im.encoding == "rgb8" || im.encoding == "bgr8",
             wide = im.encoding.find("16") != string::npos;
        bool be = f.layout.value("big_endian", false);
        Buffer samples, active;
        auto dark = black, bright = white;
        if (!wide)
            samples.resize(u64(im.width) * im.height);
        active.reserve(u64(im.width) * im.height * (wide ? 2 : rgb ? 3 : 1));
        int rIndex = im.encoding == "rgb8" ? 0 : 2;
        int bIndex = 2 - rIndex;
        for (unsigned y = 0; y < im.height; y++) {
            auto p = im.pixels.data() + y * im.stride;
            active.insert(active.end(), p, p + u64(im.width) * (wide ? 2 : rgb ? 3 : 1));
            for (unsigned x = 0; x < im.width; x++) {
                unsigned g = p[x];
                if (rgb) {
                    auto pix = p + 3 * x;
                    unsigned r = pix[rIndex], b = pix[bIndex];
                    g = (299 * r + 587 * pix[1] + 114 * b + 500) / 1000;
                    red.add(r);
                    green.add(pix[1]);
                    blue.add(b);
                }
                if (wide) {
                    g = p[x * 2 + be] + 256u * p[x * 2 + !be];

                } else {
                    samples[size_t(y) * im.width + x] = Byte(g);
                    ++hist[g];
                    black += g <= 10;
                    white += g >= 245;
                }

                gray.add(g);
            }
        }
        if (rgb) {
            red.merge(fields["red"]);
            green.merge(fields["green"]);
            blue.merge(fields["blue"]);
        }
        if (!wide)
            for (unsigned y = 1; y + 1 < im.height; y++)
                for (unsigned x = 1; x + 1 < im.width; x++) {
                    auto p = samples.data() + y * im.width + x;
                    lap.add(p[-1] + p[1] + p[im.width] + *(p - im.width) - 4 * p[0]);
                }
        bool same = prevEncoding == im.encoding && prevWidth == im.width && prevHeight == im.height;
        if (!prevEncoding.empty() && !same)
            flags.push_back("format_change");
        if (same && prevData == f.data)
            flags.push_back("repeated_bytes");
        if (same && active == prevPixels)
            flags.push_back("repeated_pixels");
        if (!wide) {
            grayN += gray.n;
            if ((black - dark) > .9 * gray.n)
                flags.push_back("dark_over_90pct");
            if ((white - bright) > .9 * gray.n)
                flags.push_back("bright_over_90pct");
        }
        frames.push_back(
            {{"dark_fraction", wide ? Json(nullptr) : Json(double(black - dark) / gray.n)},
             {"bright_fraction", wide ? Json(nullptr) : Json(double(white - bright) / gray.n)},
             {"ordinal", to_string(ord)},
             {"width", im.width},
             {"height", im.height},
             {"encoding", im.encoding},
             {"gray_bits", wide ? 16 : 8},
             {"gray_mean", gray.mean()},
             {"gray_sd", std::sqrt(gray.m2() / gray.n)},
             {"sharpness", lap.n ? Json(lap.m2() / lap.n) : Json(nullptr)},
             {"same_bytes", prevData == f.data},
             {"same_pixels", same && active == prevPixels}});
        prevData.swap(f.data);
        prevPixels.swap(active);
        prevWidth = im.width;
        prevHeight = im.height;
        prevEncoding = im.encoding;
    }
    void cloud(const Frame &f, u64 ord) {
        PointView v(f);
        auto n = u64(v.width) * v.height;
        if (!n)
            flags.push_back("empty_cloud");
        else if (n < priorPoints / 2.)
            flags.push_back("point_drop_over_50pct");
        priorPoints = n;
        auto oldBad = nonfinite;
        points += n;
        empty += !n;
        auto x = v.index("x"), y = v.index("y"), z = v.index("z"), line = v.index("ring");
        if (line < 0)
            line = v.index("line");
        static const double bounds[] = {2, 5, 10, 20, 50, 100};
        Moments offsets;
        int time = -1;
        if (f.layout.contains("point_time"))
            time = v.index(f.layout["point_time"][0]);
        struct Column {
            Moments *stats;
            std::map<int, u64> *hist;
            unsigned count;
        };
        vector<Column> columns;
        for (auto &fld : v.fields) {
            bool intensity = fld.name == "intensity" || fld.name == "reflectivity";
            columns.push_back(
                {&fields[fld.name], intensity ? &distribution[fld.name] : nullptr, fld.count});
        }
        auto &distances = fields["distance"];
        vector<double> scalar(columns.size());
        std::array<u64, 256> lineCounts{};
        std::array<u64, 256> intensityBins{};
        bool singleIntensity = std::count_if(columns.begin(), columns.end(),
                                             [](auto &c) { return c.hist != nullptr; }) == 1;
        for (u64 i = 0; i < n; i++) {
            bool invalid = false;
            for (size_t k = 0; k < columns.size(); ++k) {
                const auto &col = columns[k];
                double val = scalar[k] = v.get(i, int(k));
                invalid |= !std::isfinite(val);
                col.stats->add(val);
                if (col.hist && val >= INT_MIN && val <= INT_MAX) {
                    if (singleIntensity && val >= 0 && val < 256)
                        ++intensityBins[unsigned(val)];
                    else
                        ++(*col.hist)[int(std::floor(val))];
                }
                for (unsigned sub = 1; sub < col.count; ++sub)
                    invalid |= !std::isfinite(v.get(i, int(k), sub));
            }
            nonfinite += invalid;
            if (time >= 0)
                offsets.add(scalar[time]);
            if (line >= 0 && std::isfinite(scalar[line])) {
                double val = scalar[line];
                if (!std::signbit(val) && val < 256 && int(val) == val)
                    ++lineCounts[int(val)];
                else
                    ++lines[to_string(val)];
            }
            auto get = [&](int k) {
                return k < 0 ? std::numeric_limits<double>::quiet_NaN() : scalar[k];
            };
            auto dist = std::hypot(get(x), get(y), get(z));
            if (!std::isfinite(dist)) {
                ++bad;
                continue;
            }
            zero += dist == 0;
            distances.add(dist);
            bins[std::upper_bound(std::begin(bounds), std::end(bounds), dist) -
                 std::begin(bounds)]++;
        }
        for (int k = 0; k < 256; ++k) {
            if (lineCounts[k])
                lines[to_string(double(k))] += lineCounts[k];
            if (intensityBins[k])
                for (auto &col : columns)
                    if (col.hist)
                        (*col.hist)[k] += intensityBins[k];
        }
        timedPoints += offsets.n;
        if (nonfinite > oldBad)
            flags.push_back("nonfinite_points");
        Json frame = {{"ordinal", to_string(ord)}, {"points", n}, {"point_time_count", offsets.n}};
        if (offsets.n) {
            frame["point_time_span"] = offsets.max - offsets.min;
            frame["unit"] = f.layout["point_time"][1];
        }
        frames.push_back(frame);
    }
    void report(Json &j, Kind kind) {
        if (kind == Kind::Imu) {
            for (auto &it : fields)
                j["axes"][it.first] = it.second.json();
            return;
        }
        j["frames"] = std::move(frames);
        for (auto &it : fields)
            j[it.first] = it.second.json();
        if (kind == Kind::Image) {
            j["gray_pixels_8bit"] = grayN;
            j["gray_histogram_8bit"] = hist;
            j["dark_fraction"] = grayN ? Json(double(black) / grayN) : Json(nullptr);
            j["bright_fraction"] = grayN ? Json(double(white) / grayN) : Json(nullptr);
            j["dark_pixels"] = black;
            j["bright_pixels"] = white;
        } else {
            j["points"] = points;
            j["intensity_unit_bins"] = distribution;
            j["point_time_fraction"] = points ? Json(double(timedPoints) / points) : Json(nullptr);
            j["nonfinite_xyz"] = bad;
            j["nonfinite_fields"] = nonfinite;
            j["zero_distance"] = zero;
            j["distance_bins"] = bins;
            j["lines"] = lines;
            j["empty_frames"] = empty;
        }
    }
};
struct Interval {
    ns a, b;
    u64 row, ordinal;
    u64 size() const { return a < b ? u64(b) - a : u64(a) - b; }
};
} // namespace
// Resolve a relative interval before narrowing the output to a single channel.
// Prefer index timestamps. Reading a range must not inflate every camera/cloud payload.
Json commonRange(Source &s, const Json &channels, Json range, const string &basis) {
    if (range.is_null() || range.contains("row") || range.contains("origin_ns"))
        return range;
    std::optional<ns> earliest;
    std::set<std::pair<string, string>> domains;
    for (const auto &c : channels) {
        const auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
        string time = basis.empty() || basis == "selected" ? c.at("time_source").get<string>() : basis;
        domains.emplace(c.at("clock_id").get<string>(), time);
        valid(domains.size() == 1, "range spans multiple clocks or time sources");
        for (u64 i = 0; i < t.rows.size(); ++i) {
            checkpoint(s.cancel);
            std::optional<ns> value;
            if (s.sbin) {
                if (time == "selected")
                    value = t.selectedTimes.at(i);
                else {
                    auto r = s.sbin->at(t.name, i);
                    if (time == "record") value = r.record_ns;
                    else if (time == "header") value = r.header_ns;
                    else if (time == "timebase" && r.timebase && *r.timebase <= INT64_MAX)
                        value = ns(*r.timebase);
                }
            } else if (t.encoding == "file") {
                auto f = decode(s, t, i, c);
                if (time == "file" && f.timed) value = f.time;
                else if (time == "header") value = f.header;
            } else if (time == "record") value = t.rows[i].record;
            else if (time == "header") {
                if (t.encoding == "ros1" && t.rows[i].rosHeader != INT64_MIN)
                    value = t.rows[i].rosHeader;
                else value = rosTime(s, t, i, false);
            } else if (time == "timebase" && t.kind == Kind::Livox)
                value = rosTime(s, t, i, true);
            if (value && (!earliest || *value < *earliest))
                earliest = value;
        }
    }
    valid(earliest.has_value(), "no time to select");
    range["origin_ns"] = to_string(*earliest);
    return range;
}
Json analyze(Source &s, const Json &m, string id, string time, double factor, Json range) {
    return analyzeChannel(s, m, id, time, factor, range, false, 0);
}
Json analyzeChannel(Source &s, const Json &mapping, string sensor, string time, double factor,
                    Json range, bool variable, ns nominal, Progress progress,
                    const AnalysisIndex *index, bool timingOnly) {
    valid(nominal >= 0 && !(variable && nominal),
          "choose a positive nominal period or variable rate");
    valid(std::isfinite(factor) && factor > 1, "gap multiplier must exceed 1");
    valid(!timingOnly || (index && time.empty()), "timestamp index unavailable");
    Json config;
    if (!index)
        config = validate(s, mapping.contains("channels") ? mapping : suggestion(s));
    Json cfg;
    for (auto &c : index ? index->channels : config.at("channels"))
        if (c["id"] == sensor)
            cfg = c;
    valid(!cfg.is_null(), "unknown or disabled sensor");
    auto &topic = s.find(cfg.at("topic"), cfg.at("type"), cfg.at("stream_key"));
    const vector<ns> *stamps = nullptr;
    if (index && time.empty() && !index->stamps.empty()) {
        stamps = &index->stamps.at(topic.key);
        valid(stamps->size() == topic.rows.size(), "timestamp index size");
        if (!range.is_null() && !range.contains("row") && !range.contains("origin_ns"))
            range["origin_ns"] = to_string(index->origin);
    }
    range = commonRange(s, index ? index->channels : config.at("channels"), range, time);
    valid(!timingOnly || stamps, "missing timeline");
    if (time.empty())
        time = cfg.at("time_source");
    valid(time == "record" || time == "header" || time == "selected" || time == "file" ||
              time == "timebase",
          "unknown time basis");
    auto stamp = [&](const Frame &f, u64 row) -> std::optional<ns> {
        if (time == "header")
            return f.header;
        if (time == "record") {
            if (s.sbin)
                return s.sbin->at(topic.name, row).record_ns;
            if (topic.encoding != "file")
                return topic.rows.at(row).record;
            return {};
        }
        if (time == "timebase") {
            if (f.base && *f.base <= INT64_MAX)
                return ns(*f.base);
            return {};
        }
        valid(time != "file" || topic.encoding == "file", "expected file input");
        return f.timed ? std::optional<ns>(f.time) : std::nullopt;
    };
    std::optional<ns> origin;
    u64 low = 0, high = UINT64_MAX;
    if (!range.is_null() && !range.contains("row")) {
        auto a = integer(range.at("start"));
        valid(a >= 0, "negative range");
        low = a;
        if (range.contains("end_exclusive")) {
            auto b = integer(range.at("end_exclusive"));
            valid(b > a, "invalid time range");
            high = b;
        }
        origin = integer(range.at("origin_ns"));
    }
    vector<Interval> ds;
    vector<u64> positives;
    std::optional<ns> prev;
    Moments jitter;
    Sensors data;
    GroupStats groups;
    u64 count = 0, bytes = 0, missing = 0;
    std::optional<ns> first, last, minimum, maximum;
    std::map<ns, std::pair<u64, u64>> seconds;
    std::map<ns, u64> firstRows;
    Json values = Json::array();
    u64 failures = 0;
    string stage = (timingOnly ? "采样时序 · " : "精确分析 · ") + sensor;
    string sourceId = s.path.filename().u8string();
    for (u64 row = 0; row < topic.rows.size(); row++) {
        checkpoint(s.cancel);
        if (progress && (!(row % 64) || row + 1 == topic.rows.size()))
            progress(stage, row, topic.rows.size());
        if (range.contains("row") && range.at("row") != row)
            continue;
        Frame f;
        std::optional<ns> now;
        if (stamps)
            now = stamps->at(row);
        else if (origin && s.sbin) {
            auto rec = s.sbin->at(topic.name, row);
            f.header = rec.header_ns;
            f.base = rec.timebase;
            f.time = rec.t;
            now = stamp(f, row);
        } else {
            f = decode(s, topic, row, cfg);
            now = stamp(f, row);
        }
        if (origin) {
            if (!now || *now < *origin || u64(*now) - *origin < low ||
                u64(*now) - *origin >= high) {
                prev.reset();
                data.prevEncoding.clear();
                data.prevData.clear();
                data.runs.fill(0);
                data.priorPoints = 0;
                groups.sequence.reset();
                continue;
            }
        }
        if ((stamps || (s.sbin && origin)) && !timingOnly) {
            f = decode(s, topic, row, cfg);
            valid(stamp(f, row) == now, "source changed, reopen the dataset");
        }
        auto ord = s.sbin ? topic.rows[row].offset : row;
        if (now) {
            minimum = std::min(minimum.value_or(*now), *now);
            maximum = std::max(maximum.value_or(*now), *now);
            auto key = *now / 1000000000 - (*now % 1000000000 < 0);
            firstRows.emplace(key, row);
            auto &sec = seconds[key];
            ++sec.first;
            sec.second += f.data.size();
        }
        if (!now)
            ++missing;
        if (now && !first)
            first = now;
        if (now)
            last = now;
        if (now && prev) {
            Interval d{*prev, *now, row, ord};
            ds.push_back(d);
            if (*now > *prev)
                positives.push_back(d.size());
            jitter.add((*now >= *prev ? 1. : -1.) * d.size());
        }
        auto prior = prev;
        prev = now;
        count++;
        if (timingOnly)
            continue;
        bytes += f.data.size();
        if (topic.kind == Kind::Imu)
            data.imu(f);
        else if (topic.kind == Kind::Image)
            try {
                data.camera(f, ord);
            } catch (const std::runtime_error &e) {
                ++failures;
                data.flags.push_back(string("image_decode:") + e.what());
                data.frames.push_back({{"ordinal", to_string(ord)}, {"error", e.what()}});
                data.prevEncoding.clear();
                data.prevData.clear();
            }
        else
            data.cloud(f, ord);
        if (topic.kind != Kind::Imu) {
            auto &frame = data.frames.back();
            if (topic.type == orbvi::messageType)
                groups.observe(orbvi::sourceLayout(f.layout), frame, data.flags);
            frame["row"] = row;
            frame["time_ns"] = now ? to_string(*now) : "";
            frame["previous_ns"] = prior ? to_string(*prior) : "";
        }
        if (!now)
            data.flags.push_back("missing_time");
        for (auto &flag : data.flags)
            values.push_back(
                {{"sensor", sensor},
                 {"ordinal", to_string(ord)},
                 {"row", to_string(row)},
                 {"time_ns", now ? to_string(*now) : ""},
                 {"kind", flag},
                 {"previous_ns", prior ? to_string(*prior) : ""},
                 {"interval_ns", prior && now ? (*now < *prior ? "-" : "") +
                                                    to_string(*now < *prior ? u64(*prior) - *now
                                                                            : u64(*now) - *prior)
                                              : ""},
                 {"reason", flag},
                 {"time_source", time},
                 {"clock_id", cfg.at("clock_id")},
                 {"source_id", s.path.filename().u8string()},
                 {"stream_key", topic.key},
                 {"evidence", "source data candidate"}});
        data.flags.clear();
    }
    // Relative to this channel and interval, never compare unlike image formats.
    if (topic.kind == Kind::Image) {
        using Format = std::tuple<unsigned, unsigned, string>;
        std::map<Format, vector<Json *>> groups;
        for (auto &f : data.frames)
            if (f.contains("sharpness") && f["sharpness"].is_number())
                groups[{f.at("width").get<unsigned>(), f.at("height").get<unsigned>(),
                        f.at("encoding").get<string>()}]
                    .push_back(&f);
        for (auto &it : groups) {
            auto &g = it.second;
            if (g.size() < 10)
                continue;
            std::sort(g.begin(), g.end(),
                      [](auto a, auto b) { return a->at("sharpness") < b->at("sharpness"); });
            auto threshold = g[(g.size() - 1) / 10]->at("sharpness");
            if (threshold == g[(g.size() - 1) / 2]->at("sharpness"))
                continue;
            for (auto f : g) {
                if (f->at("sharpness") > threshold)
                    break;
                values.push_back(
                    {{"sensor", sensor},
                     {"ordinal", f->at("ordinal")},
                     {"row", to_string(f->at("row").get<u64>())},
                     {"time_ns", f->at("time_ns")},
                     {"previous_ns", f->at("previous_ns")},
                     {"kind", "low_sharpness"},
                     {"reason", "at or below P10 and below median within image format"},
                     {"source_id", sourceId},
                     {"stream_key", topic.key},
                     {"time_source", time},
                     {"clock_id", cfg.at("clock_id")},
                     {"threshold", threshold},
                     {"value", f->at("sharpness")},
                     {"evidence", "four-neighbor Laplacian variance"}});
            }
        }
    }
    checkpoint(s.cancel);
    std::sort(positives.begin(), positives.end());
    auto n = positives.size();
    u64 typical = n ? positives[(n - 1) / 2] : 0, T = nominal ? u64(nominal) : typical;
    u64 dup = 0, back = 0, gaps = 0, estimated = 0;
    Json events = Json::array();
    std::map<string, u64> histogram;
    Json timing = Json::array(), extrema = Json::array();
    // Keep peaks and reversals visible in at most 1024 time bins.
    for (size_t i = 0, step = (ds.size() + 1023) / 1024; i < ds.size(); i += step) {
        double lo = INFINITY, hi = -INFINITY;
        u64 lowRow = 0, highRow = 0;
        for (size_t k = i; k < std::min(ds.size(), i + step); k++) {
            auto &v = ds[k];
            double dt = (v.a > v.b ? -1. : 1.) * v.size();
            if (dt < lo) {
                lo = dt;
                lowRow = v.row;
            }
            if (dt > hi) {
                hi = dt;
                highRow = v.row;
            }
        }
        timing.push_back({ds[i].row, lo, hi});
        extrema.push_back({lowRow, highRow});
    }
    for (auto &d : ds) {
        auto diff = d.size();
        string key = (d.a > d.b ? "-" : "") + to_string(diff);
        ++histogram[key];
        string type;
        u64 lost = 0;
        if (!diff) {
            type = "duplicate";
            ++dup;
        } else if (d.b < d.a) {
            type = "backward";
            ++back;
        } else if (!variable && T && double(diff) > T * factor) {
            type = "gap";
            ++gaps;
            lost = std::max<u64>(1, diff / T - 1 + (diff % T >= T / 2 + T % 2));
            require(lost <= UINT64_MAX - estimated, "gap count overflow");
            estimated += lost;
        } else
            continue;
        events.push_back({{"kind", type},
                          {"ordinal", to_string(d.ordinal)},
                          {"row", to_string(d.row)},
                          {"previous_ns", to_string(d.a)},
                          {"time_ns", to_string(d.b)},
                          {"interval_ns", key},
                          {"estimated_missing", lost},
                          {"sensor", sensor},
                          {"source_id", s.path.filename().u8string()},
                          {"stream_key", topic.key},
                          {"threshold_ns", type == "gap" ? Json(factor * T) : Json(0)},
                          {"reason", type == "gap"         ? "interval exceeds configured threshold"
                                     : type == "duplicate" ? "equal timestamps"
                                                           : "timestamp decreased"},
                          {"time_source", time},
                          {"clock_id", cfg.at("clock_id")},
                          {"evidence", "adjacent timestamps"}});
    }
    Json j = {{"interval_extrema_rows", std::move(extrema)},
              {"interval_envelope_ns", std::move(timing)},
              {"sensor", sensor},
              {"mapping", cfg},
              {"time_source", time},
              {"order", "source"},
              {"source_id", sourceId},
              {"clock_id", cfg.at("clock_id")},
              {"software_version", "1.0.0"},
              {"complete", true},
              {"sampling", "exact"},
              {"source_rows", topic.rows.size()},
              {"processed_fraction", 1.0},
              {"valid_timestamps", count - missing},
              {"decoded_records", count - failures},
              {"interval_count", ds.size()},
              {"positive_intervals", n},
              {"quantile", "nearest_rank"},
              {"stats_denominator", "population"},
              {"units", {{"time", "ns"}, {"frequency", "Hz"}, {"payload", "bytes"}}},
              {"count", count},
              {"missing_time", missing},
              {"payload_bytes", to_string(bytes)},
              {"duplicate_adjacent", dup},
              {"backward_adjacent", back},
              {"gaps", gaps},
              {"estimated_missing", estimated},
              {"events", std::move(events)},
              {"interval_histogram_ns", histogram},
              {"gap_factor", factor},
              {"jitter_ns", jitter.n ? Json(jitter.sd()) : Json(nullptr)},
              {"typical_ns", nullptr},
              {"range", range},
              {"version", 1}};
    if (topic.kind == Kind::Imu) {
        j["units"]["acceleration"] = "m/s^2";
        j["units"]["angular_velocity"] = "rad/s";
    }
    if (minimum && *maximum > *minimum && !missing)
        j["payload_bytes_per_s"] = 1e9 * bytes / double(u64(*maximum) - *minimum);
    if (n) {
        j["typical_ns"] = to_string(typical);
        j["typical_hz"] = 1e9 / typical;
        j["maximum_ns"] = to_string(positives.back());
        for (size_t p : {50, 95, 99})
            j["p" + to_string(p) + "_ns"] = to_string(positives[(p * n + 99) / 100 - 1]);
    }
    if (first && last && *last > *first && !back && !missing)
        j["average_hz"] = 1e9 * (count - 1) / double(u64(*last) - *first);
    j["per_second"] = Json::array();
    for (auto &x : seconds)
        j["per_second"].push_back({{"second", to_string(x.first)},
                                   {"first_row", firstRows.at(x.first)},
                                   {"messages", x.second.first},
                                   {"bytes", to_string(x.second.second)}});
    if (minimum)
        j["coverage"] = {to_string(*minimum), to_string(*maximum)};
    j["value_events"] = std::move(values);
    j["decode_failures"] = failures;
    j["variable_rate"] = variable;
    j["nominal_ns"] = to_string(nominal);
    if (timingOnly) {
        j["scope"] = "timestamps_only";
        j["decoded_records"] = 0;
        for (auto key : {"payload_bytes", "payload_bytes_per_s", "decode_failures"})
            j.erase(key);
        j["units"].erase("payload");
        for (auto &sample : j["per_second"])
            sample.erase("bytes");
    } else
        data.report(j, topic.kind);
    if (groups.sequence)
        j["orbvi"] = groups.report();
    return j;
}
Json analyzeSet(Source &s, const Json &m, string time, double factor, Json range, bool variable,
                ns nominal, Progress progress, const AnalysisIndex *index, bool timingOnly) {
    AnalysisIndex local;
    if (!index) {
        local.channels = validate(s, m.contains("channels") ? m : suggestion(s)).at("channels");
        index = &local;
    }
    auto &channels = index->channels;
    if (!index->stamps.empty() && time.empty() && !range.is_null() && !range.contains("origin_ns"))
        range["origin_ns"] = to_string(index->origin);
    std::set<string> clocks;
    for (auto &c : channels)
        clocks.insert(c.at("clock_id").get<string>() + "/" +
                      (time.empty() ? c.at("time_source").get<string>() : time));
    range = commonRange(s, channels, range, time);
    valid(range.is_null() || clocks.size() == 1, "range spans multiple clocks");
    Json result = {{"channels", Json::array()},
                   {"common_coverage", nullptr},
                   {"events", Json::array()},
                   {"version", 1},
                   {"software_version", "1.0.0"},
                   {"complete", true},
                   {"range", range},
                   {"source_id", s.path.filename().u8string()}};
    ns lo = INT64_MIN, hi = INT64_MAX;
    if (timingOnly)
        result["scope"] = "timestamps_only";
    bool common = clocks.size() == 1;
    for (auto &c : channels) {
        auto j = analyzeChannel(s, m, c.at("id"), time, factor, range, variable, nominal, progress,
                                index, timingOnly);
        if (j.contains("coverage")) {
            lo = std::max(lo, integer(j["coverage"][0]));
            hi = std::min(hi, integer(j["coverage"][1]));
        } else
            common = false;
        for (auto key : {"events", "value_events"})
            for (auto &e : j[key])
                result["events"].push_back(e);
        result["channels"].push_back(std::move(j));
    }
    if (common && lo <= hi)
        result["common_coverage"] = {to_string(lo), to_string(hi)};
    return result;
}
void eventsCSV(const Json &j, const Path &file) {
    valid(!fs::exists(file), "existing events file");
    if (file.has_parent_path())
        fs::create_directories(file.parent_path());
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(file, std::ios::binary);
    out << "sensor,kind,ordinal,previous_ns,time_ns,interval_ns,estimated_missing,row,source_id,"
           "stream_key,evidence,threshold_ns,reason,time_source,clock_id,threshold,value\n";
    for (auto &e : j.at("events")) {
        bool first = true;
        for (auto k : {"sensor", "kind", "ordinal", "previous_ns", "time_ns", "interval_ns",
                       "estimated_missing", "row", "source_id", "stream_key", "evidence",
                       "threshold_ns", "reason", "time_source", "clock_id", "threshold", "value"}) {
            if (!first)
                out << ',';
            first = false;
            if (!e.contains(k))
                continue;
            auto str = e[k].is_string() ? e[k].get<string>() : e[k].dump();
            out << '"';
            for (auto c : str) {
                if (c == '"')
                    out << '"';
                out << c;
            }
            out << '"';
        }
        out << '\n';
    }
    out.close();
}
} // namespace studio
