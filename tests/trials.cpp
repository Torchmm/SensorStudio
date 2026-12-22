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
                              {{"format", "slambin.v1.1"},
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
