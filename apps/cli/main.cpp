#include "analysis.hpp"
#include "export.hpp"
#include "../../sdk/examples/entry.hpp"
#include <iostream>
#include <fstream>
#include <sstream>
#include <random>
#include <algorithm>
#include <numeric>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
using namespace studio;
namespace {
Json execute(const vector<string> &a, string &source) {
    string cmd = a.at(1);
    std::map<string, string> opts;
    Json range = nullptr;
    for (size_t i = 2; i < a.size(); i++) {
        auto k = a[i];
        if (k == "--relative-ns") {
            valid(i + 2 < a.size(), "expected start end");
            range = {{"mode", "relative_ns"}, {"start", a[i + 1]}, {"end_exclusive", a[i + 2]}};
            i += 2;
        } else if (k == "--chunks" || k == "--variable-rate" || k == "--full" || k == "--resume" ||
                   k == "--allow-lossy" || k == "--source-units" || k == "--scenes" || k == "--include-reversible" || k == "--benchmark")
            opts[k] = "1";
        else if (k.rfind("--", 0) == 0) {
            static std::set<string> known = {
                "--json",       "--topic",     "--ordinal", "--stream-key", "--mapping",
                "--job",        "--sensor",    "--time",    "--events",     "--order",
                "--gap-factor", "--format",    "--output",  "--channels",   "--time-ns",
                "--save-map",   "--samples",   "--seed",    "--quality",    "--intensity-field",
                "--point",      "--period-ns", "--csv", "--distances", "--preset", "--chunk-ns", "--chunk-bytes",
                "--imu-frd-to-flu"};
            valid(known.count(k) && i + 1 < a.size() && !opts.count(k), "invalid argument " + k);
            opts[k] = a[++i];
        } else {
            valid(source.empty(), "unexpected input");
            source = k;
        }
    }
    static const std::map<string, std::set<string>> allowed = {
        {"batch", {"--job", "--resume"}},
        {"merge", {"--job"}},
        {"native-stream", {"--mapping", "--channels"}},
        {"inspect", {"--json", "--mapping", "--chunks"}},
        {"clip", {"--output", "--channels", "--chunk-ns", "--chunk-bytes", "--imu-frd-to-flu"}},
        {"compare", {"--benchmark", "--distances", "--include-reversible", "--topic", "--ordinal", "--json", "--samples", "--seed", "--csv", "--scenes"}},
        {"estimate", {"--mapping", "--json"}},
        {"validate-map", {"--mapping", "--save-map", "--json"}},
        {"preview",
         {"--mapping", "--topic", "--stream-key", "--ordinal", "--time-ns", "--json", "--point"}},
        {"convert",
         {"--job", "--output", "--preset", "--mapping", "--format", "--topic", "--order", "--quality",
          "--allow-lossy", "--intensity-field", "--source-units", "--ordinal", "--chunk-ns", "--chunk-bytes", "--imu-frd-to-flu"}},
        {"analyze",
         {"--sensor", "--mapping", "--order", "--time", "--events", "--gap-factor", "--json",
          "--period-ns", "--variable-rate"}},
        {"verify", {"--full"}}};
    valid(allowed.count(cmd), "unknown command");
    for (auto &option : opts)
        valid(allowed.at(cmd).count(option.first), "unexpected option " + option.first);
    valid(range.is_null() || cmd == "estimate" || (cmd == "compare" && opts.count("--samples")) ||
              cmd == "native-stream" || cmd == "analyze" || cmd == "clip" || cmd == "convert",
          "unexpected range");
    valid(!opts.count("--ordinal") || !opts.count("--time-ns"), "choose ordinal or time");
    if (cmd == "batch" || cmd == "merge") {
        valid(source.empty() && opts.count("--job"), "expected --job");
        auto path = fs::absolute(fs::u8path(opts.at("--job")));
        return cmd == "batch" ? batchJob(path, opts.count("--resume")) : mergeJob(path);
    }
    std::set<string> frdToFlu;
    if (opts.count("--imu-frd-to-flu")) {
        auto &names = opts.at("--imu-frd-to-flu");
        valid(!source.empty() && !names.empty() && names.back() != ',',
              "expected a direct input and IMU channel ids");
        std::istringstream list(names);
        string id;
        while (std::getline(list, id, ','))
            valid(!id.empty() && frdToFlu.insert(id).second, "empty or duplicate IMU channel");
    }
    Json chunks = Json::object();
    if (opts.count("--chunk-ns"))
        chunks["span_ns"] = opts.at("--chunk-ns");
    if (opts.count("--chunk-bytes"))
        chunks["max_bytes"] = opts.at("--chunk-bytes");
    if (cmd == "convert") {
        valid(chunks.empty() || (!source.empty() && opts["--format"] == "sbin"),
              "chunk options require direct sbin output, use chunking in job files");
        if (opts.count("--preset"))
            valid(!source.empty() && opts["--format"] == "sbin" &&
                      (opts["--preset"] == "archive" || opts["--preset"] == "original"),
                  "--preset requires direct sbin output and archive or original");
        if (!source.empty()) {
            valid(!opts.count("--job") && opts.count("--format") && opts.count("--output"),
                  "expected --format and --output");
            auto map =
                opts.count("--mapping") ? yaml(fs::u8path(opts.at("--mapping"))) : Json::object();
            Source data(fs::u8path(source), {}, map);
            auto dest = fs::u8path(opts.at("--output"));
            if (opts["--format"] == "sbin") {
                if (data.sbin) {
                    valid(!opts.count("--preset"), "stored clips copy existing payloads");
                    vector<string> ids;
                    for (auto &t : data.topics)
                        ids.push_back(t.name);
                    return clip(*data.sbin, dest, ids, range, {}, {}, chunkLimits(chunks), frdToFlu);
                }
                auto plan = map.contains("channels") ? map : suggestion(data);
                Json ids = Json::array();
                for (auto &c : plan["channels"])
                    if (c["enabled"])
                        ids.push_back(c["id"]);
                return convert(data,
                               {{"version", 1}, {"format", "slambin.v1.2"}, {"channels", ids},
                                {"chunking", chunks},
                                {"compression", profile(opts.count("--preset") ? opts.at("--preset") : "archive")}},
                               dest, plan, range, {}, frdToFlu);
            }
            valid(opts.count("--topic") || data.topics.size() == 1, "specify --topic");
            auto &topic =
                data.find(opts.count("--topic") ? opts.at("--topic") : data.topics.front().name);
            ExportOptions o;
            o.allowLossy = opts.count("--allow-lossy");
            o.originalUnits = opts.count("--source-units");
            o.range = range;
            if (opts.count("--quality")) {
                auto q = integer(opts.at("--quality"));
                valid(q >= 1 && q <= 100, "quality");
                o.quality = int(q);
            }
            if (opts.count("--intensity-field"))
                o.intensity = opts.at("--intensity-field");
            if (opts.count("--order"))
                o.order = opts.at("--order");
            if (opts.count("--ordinal"))
                o.row = integer(opts.at("--ordinal"));
            if (map.contains("channels") || !range.is_null() || !frdToFlu.empty()) {
                auto cfg = validate(data, map.contains("channels") ? map : suggestion(data)).at("channels");
                o.range = commonRange(data, cfg, range);
                for (auto &c : cfg)
                    if (c["stream_key"] == topic.key)
                        o.cfg = c;
                valid(!o.cfg.empty(), "topic disabled");
            }
            if (!frdToFlu.empty()) {
                valid(frdToFlu.size() == 1 && frdToFlu.count(o.cfg.at("id").get<string>()),
                      "IMU selection must match the exported channel");
                o.imuFrdToFlu = true;
            }
            return extractStream(data, topic, dest, opts.at("--format"), o);
        }

        valid(opts.count("--job"), "expected --job");
        Path job = fs::absolute(fs::u8path(opts.at("--job")));
        Json j = Json::parse(std::ifstream(job));
        auto dir = job.parent_path();
        source = (dir / fs::u8path(j.at("source").get<string>())).u8string();
        auto dest = opts.count("--output") ? fs::u8path(opts.at("--output"))
                                           : dir / fs::u8path(j.at("output").get<string>());
        if (!range.is_null()) {
            if (j.at("range").contains("origin_ns"))
                range["origin_ns"] = j["range"]["origin_ns"];
            j["range"] = range;
        }
        auto plan = yaml(dir / fs::u8path(j.at("mapping").get<string>()));
        Source s(fs::u8path(source), {}, plan);
        return convert(s, j, dest, plan, j.at("range"));
    }
    valid(!source.empty(), "expected source");

    if (cmd == "verify")
        return verify(fs::u8path(source), opts.count("--full"));

    if (cmd == "clip") {
        valid(opts.count("--output"), "missing output");
        Reader db(fs::u8path(source));
        vector<string> ids;
        if (opts.count("--channels")) {
            std::istringstream in(opts.at("--channels"));
            string id;
            while (std::getline(in, id, ','))
                ids.push_back(id);
        } else
            for (auto &c : db.channels())
                ids.push_back(c.id);
        return clip(db, fs::u8path(opts.at("--output")), ids, range, {}, {}, chunkLimits(chunks), frdToFlu);
    }
    Source s(fs::u8path(source), {},
             opts.count("--mapping") ? yaml(fs::u8path(opts.at("--mapping"))) : Json::object(),
             [&](Source &bag) {
                 bag.prefetchHeaders = cmd == "estimate";
                 return false;
             });
    Json result;
    if (cmd == "native-stream") {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        valid(opts.count("--mapping") && opts.count("--channels"), "mapping and channels required");
        std::istringstream in(opts.at("--channels"));
        string id;
        vector<string> ids;
        while (std::getline(in, id, ','))
            ids.push_back(id);
        return nativeStream(s, s.options, ids, range, std::cout);
    }
    if (cmd == "analyze") {
        valid(opts.count("--sensor") && (!opts.count("--order") || opts["--order"] == "source"),
              "expected --sensor and source order");
        double factor = opts.count("--gap-factor") ? std::stod(opts.at("--gap-factor")) : 1.5;
        ns period = opts.count("--period-ns") ? integer(opts.at("--period-ns")) : 0;
        valid(!opts.count("--period-ns") || period > 0, "period must be positive");
        bool variable = opts.count("--variable-rate");
        result = opts["--sensor"] == "all"
                     ? analyzeSet(s, s.options, opts["--time"], factor, range, variable, period)
                     : analyzeChannel(s, s.options, opts["--sensor"], opts["--time"], factor, range,
                                      variable, period);
        if (opts.count("--events"))
            eventsCSV(result, fs::u8path(opts["--events"]));
    } else if (cmd == "compare") {
        valid(opts.count("--topic") || s.topics.size() == 1, "expected --topic");
        auto &t = s.find(opts.count("--topic") ? opts.at("--topic") : s.topics.front().name);
        valid(!opts.count("--benchmark") || opts.count("--samples"), "benchmark requires --samples");
        vector<int> distances;
        if (opts.count("--distances")) {
            const auto &list = opts.at("--distances");
            valid(!list.empty() && list.back() != ',', "expected distances 1,2,3");
            std::istringstream input(list);
            string token;
            if (opts.count("--include-reversible"))
                distances.push_back(0);
            while (std::getline(input, token, ',')) {
                valid(token == "1" || token == "2" || token == "3", "expected distances 1,2,3");
                int d = token[0] - '0';
                valid(std::find(distances.begin(), distances.end(), d) == distances.end(), "duplicate distance");
                distances.push_back(d);
            }
        } else
            distances = {0, 1, 2, 3};
        if (!range.is_null())
            range = commonRange(s, validate(s, suggestion(s)).at("channels"), range);
        valid(t.kind == Kind::Image, "image required");
        valid((!opts.count("--seed") && !opts.count("--scenes")) || opts.count("--samples"),
              "seed and scenes require samples");
        auto trial = [&](u64 i) {
            auto f = decode(s, t, i, Json::object());
            auto item = compare(f, distances);
            item["row"] = to_string(i);
            item["ordinal"] = to_string(s.sbin ? s.sbin->at(t.name, i).ordinal : i);
            return item;
        };
        if (!opts.count("--samples"))
            result = trial(opts.count("--ordinal") ? integer(opts["--ordinal"]) : 0);
        else {
            auto n = integer(opts["--samples"]);
            auto seed = opts.count("--seed") ? integer(opts["--seed"]) : 0;
            valid(n > 0 && n <= 4096 && u64(n) <= t.rows.size() && !opts.count("--ordinal"),
                  "invalid sample size or ordinal");
            result = sampleCompare(s, t, unsigned(n), seed, range, Json::object(),
                                   opts.count("--scenes"), {}, distances, opts.count("--benchmark"));
        }
        if (opts.count("--csv"))
            saveComparison(result, fs::u8path(opts.at("--csv")));
    } else if (cmd == "estimate") {
        result = estimate(s, s.options, profile("archive"), range);
    } else if (cmd == "inspect") {
        result = s.catalog();
        valid(!opts.count("--chunks") || s.sbin, "--chunks requires SlamBin");
        if (s.sbin) {
            auto &db = *s.sbin;
            result["format"] = db.format();
            result["chunk_count"] = db.chunkCount();
            if (auto limits = db.chunkLimits())
                result["chunking"] = {{"span_ns", to_string(limits->spanNs)},
                                      {"max_bytes", to_string(limits->bytes)}};
            if (opts.count("--chunks")) {
                auto &list = result["chunks"] = Json::array();
                for (u64 i = 0; i < db.chunkCount(); ++i) {
                    auto c = db.chunk(i);
                    list.push_back({{"first_ns", to_string(c.firstTime)},
                                    {"last_ns", to_string(c.lastTime)},
                                    {"first_index", to_string(c.firstIndex)},
                                    {"count", to_string(c.count)}, {"offset", to_string(c.offset)},
                                    {"bytes", to_string(c.bytes)}, {"crc32", c.crc}});
                }
            }
        }
    } else if (cmd == "preview") {
        valid(opts.count("--topic"), "expected --topic");
        const Topic *group = nullptr;
        const auto &name = opts.at("--topic");
        if (opts["--stream-key"].empty()) {
            bool physical = false;
            for (const auto &lane : s.topics) {
                physical |= lane.name == name;
                if (lane.orbvi && !lane.camera && lane.groupTopic == name) {
                    valid(!group, "ambiguous ORBVI topic, select a frame stream: " + name);
                    group = &lane;
                }
            }
            valid(!group || !physical, "ambiguous topic, specify --stream-key: " + name);
        }
        const auto &t = group ? *group : s.find(name, "", opts["--stream-key"]);
        u64 row = opts["--ordinal"] == "last"
                      ? t.rows.size() - 1
                      : integer(opts["--ordinal"].empty() ? "0" : opts["--ordinal"]);
        if (opts.count("--time-ns")) {
            ns target = integer(opts.at("--time-ns"));
            u64 best = UINT64_MAX;
            for (size_t i = 0; i < t.rows.size(); i++) {
                auto v = t.rows[i].record;
                u64 delta = v < target ? u64(target) - v : u64(v) - target;
                if (i == 0 || delta < best || (delta == best && v < t.rows[row].record)) {
                    row = i;
                    best = delta;
                }
            }
        }
        result = preview(s, t, row);
        if (group) {
            result["topic"] = name;
            result["orbvi"] = result.at("layout").at("orbvi");
            result.erase("camera_id");
            result.erase("layout");
            result.erase("bytes");
            for (const auto &lane : s.topics)
                if (lane.orbvi == group->orbvi) {
                    auto frame = preview(s, lane, row);
                    Json layout = frame.at("layout");
                    layout.erase("orbvi");
                    layout["bytes"] = frame.at("bytes");
                    layout["topic"] = lane.name;
                    result["frames"].push_back(std::move(layout));
                }
        }
        if (opts.count("--point")) {
            valid(t.kind == Kind::Livox || t.kind == Kind::PointCloud2, "point cloud required");
            Json cfg = Json::object();
            if (s.options.contains("channels")) {
                auto streams = validate(s, s.options).at("channels");
                for (auto &c : streams)
                    if (c["stream_key"] == t.key)
                        cfg = c;
            }
            auto record = s.sbin ? s.sbin->at(t.name, row).record_ns
                                 : std::optional<ns>(t.rows.at(row).record);
            result["point"] =
                inspectPoint(decode(s, t, row, cfg), integer(opts.at("--point")), record);
        }
    } else if (cmd == "validate-map") {
        Json m = opts.count("--mapping") ? yaml(fs::u8path(opts.at("--mapping"))) : suggestion(s);
        result = validate(s, m);
        if (opts.count("--save-map")) {
            for (auto &c : m["channels"])
                if (c.at("enabled").get<bool>())
                    for (auto &v : result["channels"])
                        if (v["topic"] == c["topic"] && v["type"] == c["type"] &&
                            (!c.contains("stream_key") || c["stream_key"] == v["stream_key"]))
                            c = v;
            result = m;
            opts["--json"] = opts.at("--save-map");
        }
    } else
        throw Error(2, "args", "unknown command");
    if (opts.count("--json")) {
        auto p = fs::u8path(opts.at("--json"));
        if (fs::exists(p))
            throw Error(5, "output", "file exists");
        if (p.has_parent_path())
            fs::create_directories(p.parent_path());
        std::ofstream out(p, std::ios::binary);
        out << result.dump(2);
        out.close();
        if (!out)
            throw Error(5, "output", "cannot write");
    }
    return result;
}
} // namespace
static int run(int argc, char **argv) {
    if (argc < 2 || string(argv[1]) == "--help") {
        std::cout << "sensorstudio inspect SOURCE [--chunks] [--json FILE]\npreview SOURCE --topic NAME "
                     "[--ordinal N|last | --time-ns RECORD] [--stream-key KEY]\nvalidate-map "
                     "SOURCE [--mapping MAP] [--save-map FILE]\nconvert --job JOB [--relative-ns "
                     "START END] [--output FILE]\nverify FILE [--full]\n"
                     "estimate SOURCE [--mapping MAP] [--relative-ns A B]\nanalyze SOURCE --sensor "
                     "ID|all [--variable-rate | --period-ns NS] [--mapping MAP] [--time "
                     "header|record|selected|file] [--events CSV] [--json FILE]\n"
                      "compare SOURCE [--topic TOPIC] [--distances 1,2,3] [--include-reversible] "
                     "[--ordinal N | --samples N --seed S [--scenes] [--benchmark]] "
                     "[--csv "
                     "FILE]\nclip SBIN "
                     "--output FILE "
                     "[--relative-ns START END] [--channels IDS]\n"
                     "batch --job LIST [--resume]\nmerge --job MANIFEST\n"
                     "SlamBin 1.2 convert/clip options [--chunk-ns N] [--chunk-bytes N]\n"
                     "Direct convert/clip [--imu-frd-to-flu imu0[,imu1]] rotates selected IMUs only\n"
                     "convert SOURCE --format sbin|imu-bin|csv|txt|original|png|pcd|jpeg|xyzi "
                     "--output PATH [--preset archive|original] [--allow-lossy] [--quality N] [--intensity-field NAME] "
                     "[--mapping MAP] [--topic TOPIC]\n";
        return argc < 2 ? 2 : 0;
    }
    string src;
    auto report = [&](Error e) {
        std::cerr << e.report(fs::u8path(src).filename().u8string())
                         .dump(-1, ' ', false, Json::error_handler_t::replace)
                  << "\n";
        return e.code;
    };
    try {
        auto j = execute(vector<string>(argv, argv + argc), src);
        std::cout << j.dump() << "\n";
        return j.value("failed", 0) ? 5 : 0;
    } catch (const Error &e) {
        return report(e);
    } catch (const Json::exception &e) {
        return report(Error(2, "config", e.what()));
    } catch (const std::exception &e) {
        return report(Error(4, "read", e.what()));
    }
}
