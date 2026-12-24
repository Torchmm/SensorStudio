#include <slambin/writer.hpp>
#include <iostream>
#include <fstream>
using namespace slambin;
namespace fs = std::filesystem;
void check(bool v) {
    if (!v)
        throw std::runtime_error("writer test");
}
template <class F> void rejects(F f) {
    try {
        f();
    } catch (const std::exception &) {
        return;
    }
    check(false);
}
int main() try {
    fs::path out = "writer-test.sbin";
    Json m = {{"clock_id", "a"},
              {"time_source", "header"},
              {"source_topic", "any"},
              {"source_encoding", "raw"},
              {"source_type", "imu"}};
    auto append = [](Writer &w, u64 i, ns t) {
        std::array<Byte, 56> buf{};
        for (unsigned k = 0; k < 8; k++)
            buf[k] = Byte(u64(t) >> (8 * k));
        w.append(0, {i, t, t, {}, {}}, buf.data(), buf.size(), Json::object());
    };
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        append(w, 0, 0);
        w.cancel();
        rejects([&] { w.finish(); });
    }
    check(!fs::exists(out));
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        append(w, 1, 0);
        rejects([&] { append(w, 0, 0); });
        rejects([&] { w.finish(); });
    }
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        rejects([&] { w.append(0, {0, 0}, nullptr, 1, Json::object()); });
    }
    check(!fs::exists(out));
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        append(w, 3, 0);
        append(w, 5, 0);
        append(w, 8, -10);
        append(w, 9, INT64_MAX);
        append(w, 11, INT64_MIN);
        check(w.finish() == 5);
        rejects([&] { w.finish(); });
    }
    rejects([&] { Writer w(out); });
    {
        Reader r(out);
        r.verify();
        int calls = 0;
        rejects([&] { r.verifyInterruptible(true, [&] { return ++calls == 2; }); });
        check(calls == 2);
        r.verifyFull();
        check(r.format() == "slambin.v1.2" && r.chunkCount() == 3);
        check(r.chunk(1).firstTime == -10 && r.chunk(1).lastTime == 0 && r.chunk(1).count == 3);
        check(r.lowerBoundChunk(INT64_MIN) == 0 && r.lowerBoundChunk(-1) == 1 &&
              r.lowerBoundChunk(INT64_MAX) == 2);
        rejects([&] { r.chunk(3); });
        check(!r.at("i", 0).record_ns && r.at("i", 0).header_ns == 0);
        check(r.nearest("i", 0, 0)->ordinal == 3 && r.nearest("i", 1, 1)->ordinal == 3);
        check(!r.nearest("i", -5, 4) && r.nearest("i", -5, 5)->ordinal == 8);
        check(r.nearest("i", INT64_MIN, 0)->ordinal == 11 &&
              r.nearest("i", INT64_MAX, 0)->ordinal == 9);
        rejects([&] { r.nearest("i", 0, -1); });
    }
    fs::remove(out);
    {
        Writer w(out, {}, UINT64_MAX);
        w.add("i", Kind::Imu, m);
        append(w, 0, 0);
        bool noSpace = false;
        try {
            w.finish();
        } catch (std::runtime_error &e) {
            noSpace = std::string(e.what()).find("disk space") != std::string::npos;
        }
        check(noSpace && !fs::exists(out));
    }
    {
        bool stop = false;
        Writer w(out, [&] { return stop; });
        w.add("i", Kind::Imu, m);
        append(w, 0, 0);
        stop = true;
        rejects([&] { w.finish(); });
        check(!fs::exists(out));
    }
    rejects([&] { Writer w(out, {}, 0, {0, 1}); });
    {
        Writer w(out, {}, 0, {5, 112});
        w.add("z", Kind::Imu, m);
        w.add("a", Kind::Imu, m);
        w.add("empty", Kind::Imu, m);
        append(w, 7, 5);
        append(w, 9, 0);
        append(w, 12, 0);
        std::array<Byte, 56> zero{};
        w.append(1, {99, 0}, zero.data(), zero.size(), Json::object());
        check(w.finish() == 4 && w.chunkCount() == 3);
        Reader db(out);
        db.verifyFull();
        check(db.chunkLimits()->spanNs == 5 && db.chunkLimits()->bytes == 112);
        check(db.chunk(0).count == 2 && db.chunk(1).count == 1);
        check(db.lowerBoundChunk(0) == 0 && db.lowerBoundChunk(1) == 2 &&
              db.lowerBoundChunk(6) == 3);
        auto all = db.query({});
        u64 pos = db.chunk(0).offset;
        for (auto expected : {99, 9, 12, 7}) {
            auto r = all.next();
            check(r && r->ordinal == u64(expected) && r->storedOffset() == pos);
            pos += 56;
        }
        check(all.end() && db.query({"empty"}).end());
        auto local = db.query({"z"}, Order::Time, 0, 5);
        check(local.next()->ordinal == 9 && local.next()->ordinal == 12 && local.end());
        local.seek(0);
        check(local.next()->ordinal == 9);
        auto source = db.query({"z"}, Order::Source);
        source.seekOrdinal(12);
        check(source.previous()->ordinal == 9);
        auto block = db.readImuBlock("z", 0, 3);
        check(block[0].t == 5 && block[1].t == 0 && block[2].t == 0);
    }
    fs::remove(out);
#if SBIN_HAS_IMAGES
    // Discard a staged JXL trial without disturbing another sensor or
    // carrying over its ordinals, partial bytes, layout or metadata overrides.
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        auto image = w.add("cam", Kind::Jxl, m);
        append(w, 5, 12);
        Byte pixel = 19;
        w.append(image, {10, 10}, &pixel, 1, Json{{"trial", 1}});
        w.append(image, {11, 11}, &pixel, 1, Json{{"trial", 2}});
        w.resolveImageTrial(image, "larger", 0);
        w.append(image, {0, 1}, &pixel, 1, {{"codec", "raw"}, {"encoding", "mono8"},
                                           {"width", 1}, {"height", 1}, {"step", 1}});
        check(w.finish() == 2);
        Reader db(out);
        db.verifyFull();
        auto r = db.at("cam", 0);
        check(r.channel().kind == Kind::Image && r.channel().meta.at("trial_bytes") == "2" &&
              r.channel().meta.at("fallback") == "larger" && !r.channel().meta.contains("overrides") &&
              !r.layout().contains("trial") && r.stored().data()[0] == pixel);
    }
    fs::remove(out);
#endif
    {
        Writer w(out);
        w.add("i", Kind::Imu, m);
        rejects([&] { w.resolveImageTrial(0, "", 0); });
        rejects([&] { w.finish(); });
    }
    check(!fs::exists(out));
    std::cout << "PASS S02 S05\n";
    return 0;
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
