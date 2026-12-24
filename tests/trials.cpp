#include "export.hpp"
#include "codecs.hpp"
#include <iostream>
#include "../sdk/examples/entry.hpp"
using namespace studio;
static int run(int argc, char **argv) try {
    if (argc != 2)
        return 2;
    Path dir = fs::u8path(argv[1]);
    auto mapping = yaml("examples/mapping.yaml");
    // Exercise eviction and alternating IMU/video reads using real bag bytes.
    {
        Source::ChunkWindow cache;
        Source bag("fixtures/trial.bag", {}, mapping);
        require(!bag.chunks.empty(), "missing ROS chunk");
        const auto original = bag.chunk(0);
        // Slice the uncompressed fixture into distinct byte windows, leaving the
        // file intact. Only chunk() is under test, not ROS message decoding.
        const auto offset = bag.chunks.front().offset;
        require(bag.chunks.front().codec == "none" && original.size() >= 12 * 1024,
                "expected uncompressed trial bag");
        bag.playbackWindow = &cache;
        for (int i = 0; i < 12; ++i)
            bag.chunks.push_back({offset + i * 1024, 1024, 1024, "none"});
        auto check = [&](unsigned i) {
            const auto &data = bag.chunk(unsigned(bag.chunks.size()) - 12 + i);
            require(data.size() == 1024 &&
                        std::equal(data.begin(), data.end(), original.begin() + i * 1024),
                    "wrong cached bag bytes");
            require(cache.size() <= 8, "unbounded playback cache");
        };
        auto before = bag.chunkLoads;
        for (unsigned i = 0; i < 40; ++i)
            check(i % 4);
        require(bag.chunkLoads == before + 4, "reloaded an active bag chunk");
        for (unsigned i = 4; i < 12; ++i)
            check(i);
        check(0);
        require(bag.chunkLoads == before + 13, "expected reload after eviction");
        std::cout << "PASS interleaved bag reads, byte equality and eviction" << std::endl;
    }
    for (auto input : {"fixtures/trial.bag", "fixtures/trial_db3"}) {
        Source source(input, {}, mapping);
        auto plans = validate(source, mapping).at("channels");
        size_t count = 0;
        for (auto &plan : plans) {
            auto &topic = source.find(plan.at("topic"));
            for (u64 i = 0; i < topic.rows.size(); i++) {
                auto frame = decode(source, topic, i, plan);
                require(rosTime(source, topic, i, false) == frame.header,
                        "timeline Header mismatch");
                if (topic.kind == Kind::Livox)
                    require(u64(rosTime(source, topic, i, true)) == frame.base,
                            "timeline timebase mismatch");
                ++count;
            }
        }
        require(count == 517, "timeline row count");
        std::cout << input << " Header and Livox timebase checked " << count << std::endl;
    }
    // Prefix reads must resolve the actual rowid, including non-standard schemas.
    {
        for (auto name : {"nonalias.db3", "shadow.db3", "without.db3"}) {
            Source indexed(dir / name, {}, mapping);
            auto plans = validate(indexed, mapping).at("channels");
            for (const auto &plan : plans) {
                auto &topic = indexed.find(plan.at("topic"));
                for (u64 i = 0; i < topic.rows.size(); ++i)
                    require(rosTime(indexed, topic, i, false) ==
                                decode(indexed, topic, i, plan).header,
                            "prefix read aliased an unrelated SQLite row");
            }
        }
        std::cout << "PASS SQLite independent rowid, shadow and WITHOUT ROWID" << std::endl;
    }
    Source src("fixtures/trial.bag", {}, mapping);
    auto cfg = validate(src, mapping).at("channels");
    Json ids = Json::array();
    const Topic *camera = nullptr;
    for (auto &c : cfg) {
        ids.push_back(c.at("id"));
        if (c.at("id") == "cam0")
            camera = &src.find(c.at("topic"));
    }
    require(camera, "no camera");
    auto range =
        Json{{"mode", "relative_ns"}, {"start", "500000000"}, {"end_exclusive", "1000000000"}};
    auto compare1 = sampleCompare(src, *camera, 3, 91, range);
    auto compare2 = sampleCompare(src, *camera, 3, 91, range);
    for (int i = 0; i < 3; ++i)
        require(compare1.at("frames")[i]["row"] == compare2.at("frames")[i]["row"],
                "sample reproducibility");
    for (int d = -1; d < 4; ++d) {
        auto out = dir / (to_string(d) + ".frame");
        saveVariant(src, *camera, 0, d, out);
        auto f = decode(src, *camera, 0, Json::object());
        auto expected = d < 0 ? f.data : encodeImage(f, d).data;
        std::ifstream input(out, std::ios::binary);
        Buffer actual((std::istreambuf_iterator<char>(input)), {});
        require(actual == expected, "frame download mismatch");
    }
    for (auto config : {profile("original"), profile("archive"), profile("balanced", 2, true),
                        profile("compact", 3, true)}) {
        auto report = estimate(src, mapping, config, range, 4096);
        auto path = dir / (config.at("preset").get<string>() + ".sbin");
        std::set<string> stages;
        auto result = convert(src,
                              {{"format", "slambin.v1.2"},
                               {"version", 1},
                               {"channels", ids},
                               {"compression", config}},
                              path, mapping, range, [&](const string &stage, u64 done, u64 total) {
                                  require(done <= total, "invalid progress");
                                  stages.insert(stage);
                              });
        require(stages.size() >= 7, "missing range, write or verification stages");
        Reader db(path);
        db.verifyFull();
        u64 bytes = 0, total = 0;
        for (auto &c : db.channels())
            for (u64 i = 0; i < c.count; ++i) {
                bytes += db.at(c.id, i).storedSize();
                ++total;
            }
        require(total == 127 && report.at("payload_bytes") == to_string(bytes) &&
                    report.at("index_bytes") == to_string(total * 112),
                "capacity mismatch");
        u64 payload = 0;
        for (auto &item : result.at("channels"))
            payload += std::stoull(item.at("payload_after").get<string>());
        require(payload == bytes && result.at("bytes") == to_string(fs::file_size(path)),
                "receipt size mismatch");
        Reader only(path);
        auto one = only.query({"imu0"});
        while (auto r = one.next())
            r->imu();
        auto stats = only.stats();
        require(!stats.images && !stats.clouds, "unselected decoding");
        std::cout << config["preset"] << " checked payload " << bytes << " index " << total * 112
                  << " rows " << total << std::endl;
    }
    // Export from the same time snapshot as the desktop. A stale clock or
    // different timestamp source must force a reread for only that channel.
    AnalysisIndex index;
    index.channels = cfg;
    for (const auto &c : cfg) {
        const auto &t = src.find(c.at("topic"));
        auto &times = index.stamps[t.key];
        for (size_t i = 0; i < t.rows.size(); ++i)
            times.push_back(decode(src, t, i, c).time);
    }
    auto job = Json{{"format", "slambin.v1.2"}, {"version", 1}, {"channels", ids},
                    {"compression", profile("archive")}};
    auto reference = dir / "archive.sbin";
    for (int mismatch = 0; mismatch < 3; ++mismatch) {
        index.channels = cfg;
        if (mismatch)
            index.channels[0][mismatch == 1 ? "clock_id" : "time_source"] = "different";
        auto out = dir / ("indexed-" + to_string(mismatch) + ".sbin");
        auto result = convert(src, job, out, mapping, range, {}, {}, &index);
        for (size_t i = 0; i < cfg.size(); ++i)
            require(result.at("channels").at(i).at("indexed_times") == (!mismatch || i != 0),
                    "wrong timestamp index used");
        std::ifstream a(reference, std::ios::binary), b(out, std::ios::binary);
        require(a && b && std::equal(std::istreambuf_iterator<char>(a), std::istreambuf_iterator<char>(),
                                      std::istreambuf_iterator<char>(b), std::istreambuf_iterator<char>()),
                "indexed export differs");
    }
    bool abort = false;
    src.cancel = [&] { return abort; };
    auto interrupted = dir / "interrupted.sbin";
    try {
        convert(src, job, interrupted, mapping, nullptr, [&](const string &, u64 done, u64) {
            abort = done >= 64;
        });
        throw std::logic_error("in-flight conversion ignored cancel");
    } catch (const Error &e) {
        require(e.code == 6 && !fs::exists(interrupted), "partial compressed output published");
    }
    for (auto &p : fs::directory_iterator(dir))
        require(p.path().extension() != ".part", "abandoned compression spool");
    std::cout << "PASS time index reuse, stale clock rejection, byte parity and in-flight cancellation\n";
    int hits = 0;
    src.cancel = [&] { return ++hits >= 5; };
    auto cancelled = [&](auto work) {
        hits = 0;
        try {
            work();
        } catch (const Error &e) {
            if (e.code == 6)
                return;
            throw;
        }
        throw std::logic_error("did not cancel");
    };
    cancelled([&] { sampleCompare(src, *camera, 4, 123); });
    cancelled([&] { estimate(src, mapping, profile("archive"), range); });
    cancelled([&] { extractStream(src, *camera, dir / "cancelled", "png", {}); });
    require(!fs::exists(dir / "cancelled"), "partial output published");
    std::cout << "PASS downloads, seeded trial, IMU only, cancellation" << std::endl;
    return 0;
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
