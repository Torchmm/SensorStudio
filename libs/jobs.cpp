#include "export.hpp"
#include <slambin/writer.hpp>
#include <queue>
#include <algorithm>
#include <zlib.h>
namespace studio {
namespace {
Path pathAt(const Path &root, const Json &name) { return root / fs::u8path(name.get<string>()); }
Json fingerprint(const Path &path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "cannot open input");
    Buffer data(1 << 20);
    uLong crc = 0;
    while (in) {
        in.read((char *)data.data(), data.size());
        crc = crc32(crc, data.data(), unsigned(in.gcount()));
    }
    require(in.eof(), "read error");
    return {fs::file_size(path), crc};
}
Json signature(const Path &p) {
    if (!fs::is_directory(p))
        return fingerprint(p);
    Json files = Json::object();
    for (auto &entry : fs::directory_iterator(p)) {
        auto &f = entry.path();
        if (f.extension() == ".db3" || f.filename() == "metadata.yaml")
            files[f.filename().u8string()] = fingerprint(f);
    }
    valid(!files.empty(), "batch directories require ROS 2 db3");
    return files;
}
Json structural(Json layout) {
    Json fields = Json::object();
    for (auto key : {"fields", "point_step", "big_endian", "encoding", "mode", "codec", "distance",
                     "frame_id"})
        if (layout.contains(key))
            fields[key] = layout.at(key);
    return fields;
}
struct Input {
    string id;
    Reader db;
};
struct Pending {
    size_t part;
    Cursor cursor;
    Record record;
};
} // namespace
Json mergeJob(const Path &spec, Cancel stop) {
    auto job = Json::parse(std::ifstream(spec));
    auto root = spec.parent_path();
    auto out = pathAt(root, job.at("output"));
    valid(job.at("version") == 1 && job.at("sources").is_array() && job["sources"].size() >= 2,
          "merge needs at least two sources");
    vector<Input> inputs;
    std::set<string> names;
    string domain = job.at("clock_id");
    valid(!domain.empty(), "declare a shared clock");
    std::map<string, vector<size_t>> groups;
    for (auto &item : job.at("sources")) {
        checkpoint(stop);
        string id = item.at("source_id");
        valid(!id.empty() && names.insert(id).second, "duplicate source_id");
        inputs.push_back({id, Reader(pathAt(root, item.at("path")))});
        auto &db = inputs.back().db;
        db.verifyInterruptible(true, stop);
        for (auto &c : db.channels()) {
            valid(c.meta.at("clock_id") == domain, "clock mismatch: " + c.id);
            valid(!c.meta.contains("merge_sources"), "nested merge requires flattened provenance");
            groups[c.id].push_back(inputs.size() - 1);
        }
    }
    Writer w(out, stop);
    for (auto &pair : groups) {
        auto &id = pair.first;
        auto channel = [&](size_t i) -> const Channel & {
            for (auto &c : inputs[i].db.channels())
                if (c.id == id)
                    return c;
            throw std::runtime_error("unknown channel");
        };
        auto &base = channel(pair.second.front());
        auto meta = base.meta;
        meta.erase("overrides");
        auto schema = structural(meta.at("layout"));
        Json origins = Json::array();
        auto later = [](const Pending &a, const Pending &b) {
            return std::tie(a.record.t, a.part, a.record.ordinal) >
                   std::tie(b.record.t, b.part, b.record.ordinal);
        };
        std::priority_queue<Pending, vector<Pending>, decltype(later)> q(later);
        for (auto i : pair.second) {
            auto &c = channel(i);
            valid(c.kind == base.kind, "incompatible encoding: " + id);
            for (auto key : {"source_topic", "source_type", "time_source", "source_encoding",
                             "mapping", "compression", "losses", "imu_frame", "livox_point_time_base"})
                valid(c.meta.value(key, Json()) == meta.value(key, Json()),
                      "incompatible " + string(key) + ": " + id);
            auto view = inputs[i].db.query({id});
            if (auto r = view.next())
                q.push({i, std::move(view), *r});
            origins.push_back({{"id", inputs[i].id},
                               {"count", to_string(c.count)},
                               {"source_id", c.meta.value("source_id", "")}});
        }
        meta["merge_sources"] = origins;
        meta.erase("origin_ns");
        meta.erase("source_id");
        meta.erase("sources");
        auto slot = w.add(id, base.kind, meta);
        u64 n = 0;
        while (!q.empty()) {
            checkpoint(stop);
            auto p = q.top();
            q.pop();
            auto &r = p.record;
            auto layout = r.layout();
            valid(structural(layout) == schema, "record layout conflict: " + id);
            valid(!layout.contains("source_id") && !layout.contains("source_ordinal"),
                  "provenance conflict");
            layout["source_id"] = inputs[p.part].id;
            layout["source_ordinal"] = to_string(r.ordinal);
            auto b = r.stored();
            w.append(slot, {n++, r.t, r.header_ns, r.record_ns, r.timebase}, b.data(), b.size,
                     layout, r.codec() == "shuffle+zstd");
            if (auto next = p.cursor.next()) {
                p.record = *next;
                q.push(std::move(p));
            }
        }
    }
    auto count = w.finish();
    return {{"status", "complete"}, {"written", to_string(count)},
            {"format", "slambin.v1.2"}, {"chunk_count", w.chunkCount()}};
}
Json batchJob(const Path &spec, bool resume, Cancel stop) {
    auto job = Json::parse(std::ifstream(spec));
    auto root = spec.parent_path();
    auto tpl = job.at("template");
    auto mapping = yaml(pathAt(root, tpl.at("mapping")));
    valid(job.at("version") == 1 && job.at("items").is_array() && !job.at("items").empty(),
          "invalid batch");
    Json results = Json::array();
    unsigned failed = 0;
    for (auto &item : job.at("items")) {
        Json row = {{"index", results.size()}};
        try {
            auto src = pathAt(root, item.at("source")), out = pathAt(root, item.at("output"));
            auto ledger = out;
            ledger += ".done.json";
            auto input = src.filename() == "metadata.yaml" ? src.parent_path() : src;
            Json key = {{"input", signature(input)},
                        {"template", tpl},
                        {"mapping", mapping},
                        {"item", item}};
            if (resume && fs::exists(ledger) && fs::exists(out)) {
                auto saved = Json::parse(std::ifstream(ledger));
                valid(saved.at("key") == key && saved.at("output") == fingerprint(out),
                      "stale checkpoint");
                row["result"] = verify(out, true);
                row["status"] = "verified";
            } else {
                valid(!fs::exists(out) && !fs::exists(ledger), "existing output or checkpoint");
                Source data(src, stop, mapping);
                auto range = item.value("range", Json());
                row["result"] = convert(data, tpl, out, mapping, range);
                auto check = verify(out, true);
                Json saved = {{"key", key}, {"output", fingerprint(out)}};
                auto tmp = ledger;
                tmp += ".part";
                valid(!fs::exists(tmp), "existing partial checkpoint");
                std::ofstream stream(tmp, std::ios::binary);
                stream << saved.dump();
                stream.close();
                require(bool(stream), "checkpoint write failed");
                fs::rename(tmp, ledger);
                row["status"] = "complete";
            }
        } catch (const std::exception &e) {
            checkpoint(stop);
            ++failed;
            row["status"] = "failed";
            row["reason"] = e.what();
        }
        results.push_back(std::move(row));
    }
    return {{"failed", failed}, {"items", results}};
}
// stdout is a sequence of JSON lines with exactly 'size' binary bytes after each message line.
Json nativeStream(Source &s, const Json &map, const vector<string> &ids, const Json &range,
                  std::ostream &out) {
    auto plan = validate(s, map).at("channels");
    std::set<string> wanted(ids.begin(), ids.end());
    valid(!ids.empty() && wanted.size() == ids.size(), "provide unique channel IDs");
    struct Lane {
        const Topic *topic;
        Json cfg;
        u64 row = 0;
    };
    vector<Lane> lanes;
    Json streams = Json::array();
    std::set<string> names, clocks;
    ns origin = INT64_MAX;
    for (auto &c : plan)
        if (wanted.erase(c.at("id").get<string>())) {
            auto &t = s.find(c.at("topic"), c.at("type"), c.at("stream_key"));
            valid(!t.orbvi, "ORBVI grouped input: use .sbin, native ROS rewrite is not supported");
            valid((t.encoding == "ros1" || t.encoding == "cdr") && names.insert(t.name).second,
                  "needs unique ROS inputs");
            clocks.insert(c.at("clock_id"));
            streams.push_back({{"topic", t.name},
                               {"type", t.type},
                               {"encoding", t.encoding},
                               {"definition", t.definition},
                               {"hash", t.digest}});
            lanes.push_back({&t, c});

        }
    valid(wanted.empty() && clocks.size() == 1, "channel or clock conflict");
    ns low = 0, high = 0;
    if (!range.is_null()) {
        origin = integer(commonRange(s,plan,range).at("origin_ns"));
        low = integer(range.at("start"));
        high = integer(range.at("end_exclusive"));
        valid(low >= 0 && low < high, "invalid relative range");
    }
    out << Json{{"streams", streams}}.dump() << '\n';
    auto key = [&](size_t k) {
        auto &r = lanes[k].topic->rows[lanes[k].row];
        return std::make_pair(r.volume, r.offset);
    };
    auto later = [&](size_t i, size_t j) { return key(i) > key(j); };
    std::priority_queue<size_t, vector<size_t>, decltype(later)> q(later);
    for (size_t i = 0; i < lanes.size(); i++)
        if (!lanes[i].topic->rows.empty())
            q.push(i);
    u64 count = 0;
    while (!q.empty()) {
        auto i = q.top();
        q.pop();
        auto &lane = lanes[i];
        auto &t = *lane.topic;
        auto n = lane.row++;
        auto f = decode(s, t, n, lane.cfg);
        auto dt = u64(f.time) - u64(origin);
        if (range.is_null() || (dt >= u64(low) && dt < u64(high))) {
            auto bytes = s.read(t, n);
            out << Json{{"slot", i},
                        {"record", t.rows[n].record},
                        {"header", f.header.value()},
                        {"size", bytes.size()}}
                       .dump()
                << '\n';
            out.write((const char *)bytes.data(), bytes.size());
            require(bool(out), "pipe closed");
            ++count;
        }
        if (lane.row < t.rows.size())
            q.push(i);
    }
    return {{"end", count}};
}
} // namespace studio
