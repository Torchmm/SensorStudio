#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <slambin/reader.hpp>
#include <tuple>
using namespace slambin;
namespace fs = std::filesystem;
void ok(bool x, const char *msg) {
    if (!x)
        throw std::runtime_error(msg);
}
template <class F> void rejects(F fn) {
    try {
        fn();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error("expected rejection");
}
#include "../examples/entry.hpp"
static int run(int argc, char **argv) try {
    if (argc == 3 && std::string(argv[1]) == "--windows") {
        auto path = fs::u8path(argv[2]);
        ok(fs::file_size(path) > 256ull * 1024 * 1024, "requires a windowed input");
        using Hold = std::pair<Bytes, std::vector<Byte>>;
        std::vector<Hold> saved;
        {
            Reader db(path);
            u64 count = 0;
            for (const auto &c : db.channels())
                if (c.id == "lidar0")
                    count = c.count;
            ok(count > 200, "requires lidar0");
            std::vector<std::future<Hold>> readers;
            for (u64 i = 0; i < 4; ++i)
                readers.emplace_back(std::async(std::launch::async, [&, i] {
                    auto first = db.at("lidar0", i * count / 4);
                    auto bytes = first.stored();
                    Hold held{bytes, std::vector<Byte>(bytes.data(), bytes.data() + bytes.size)};
                    for (u64 j = 1; j <= 64; ++j) {
                        auto record = db.at("lidar0", (i * count / 4 + j * count / 17) % count);
                        auto current = record.stored();
                        ok(current.size == record.storedSize() && current.size, "window read");
                    }
                    return held;
                }));
            for (auto &thread : readers)
                saved.push_back(thread.get());
            int checks = 0;
            rejects([&] { db.verifyInterruptible(false, [&] { return ++checks == 10; }); });
            ok(checks == 10, "cancelled verification");
            ok(db.stats().images == 0 && db.stats().clouds == 0, "unrequested decode");
        }
        for (auto &held : saved)
            ok(std::equal(held.second.begin(), held.second.end(), held.first.data()), "stale view");
        std::cout << "PASS 4 concurrent readers, 256 jumps, cancellation, pinned bytes after "
                     "destruction\n";
        return 0;
    }
    if (argc != 2)
        return 2;
    auto base = fs::u8path(argv[1]);
    constexpr ns T = 1700000000000000001LL;
    Reader raw(base / "reference.sbin"), arc(base / "reference_archive.sbin"),
        small(base / "reference_compact.sbin"), clip(base / "reference_clip.sbin"),
        mix(base / "mixed.sbin");
    for (auto x : {raw, arc, small, clip, mix})
        x.verify();
    ok(raw.channels().size() == 5, "channels");
    ok(clip.at("imu0", 0).ordinal == 100 && clip.atOrdinal("imu0", 100).row == 0, "ordinal vs row");
    rejects([&] { clip.atOrdinal("imu0", 0); });
    rejects([&] { raw.at("imu0", 397); });
    rejects([&] { raw.at("bogus", 0); });
    rejects([&] { raw.at("cam0", 0).imu(); });
    int count = 0;
    ns prev = 0;
    raw.scan(
        {},
        [&](const Record &r) {
            ok(prev <= r.t, "time order");
            prev = r.t;
            ++count;
            return true;
        },
        T + 500000000, T + 1000000000);
    ok(count == 127, "clip range");
    count = 0;
    raw.scan(
        {"imu0"},
        [&](const Record &r) {
            ok(r.ordinal == 39 + u64(count), "stable duplicates");
            ++count;
            return true;
        },
        T + 195000000, T + 195000001);
    ok(count == 2, "duplicate timestamps");
    ok(raw.at("imu0", 80).t < raw.at("imu0", 79).t, "source order");
    std::ifstream imu(base / "imu_expected.bin", std::ios::binary);
    for (int j = 0; j < 397; j++) {
        Byte x[56];
        imu.read(reinterpret_cast<char *>(x), 56);
        ok(bool(imu) && std::memcmp(x, small.at("imu0", j).stored().data(), 56) == 0, "IMU bytes");
    }
    auto worker = [&]() {
        int n = 0;
        small.scan({"imu0"}, [&](const Record &r) {
            auto v = r.imu();
            ok(v.t == r.t && v.accel[2] == 9.81 && v.gyro[0] == 0.125, "imu");
            ++n;
            return true;
        });
        return n;
    };
    auto fut = std::async(std::launch::async, worker);
#if SBIN_HAS_IMAGES
    for (auto id : {"cam0", "cam1"})
        for (int i = 0; i < 40; i++) {
            int j = (i * 17) % 40;
            auto a = raw.at(id, j).image(), b = arc.at(id, j).image(), c = small.at(id, j).image();
            ok(a.width == 32 && b.width == 32 && c.width == 32 && a.height == 24 &&
                   b.height == 24 && c.height == 24,
               "image size");
            for (unsigned y = 0; y < 24; ++y)
                ok(!std::memcmp(a.pixels.data() + y * a.stride, b.pixels.data() + y * b.stride, 32),
                   "lossless image");
        }
    auto x = mix.at("jpeg", 0).image(), y = mix.at("rev", 0).image();
    ok(x.pixels.size == y.pixels.size &&
           !std::memcmp(x.pixels.data(), y.pixels.data(), x.pixels.size),
       "JPEG reconstruction");
    ok(mix.at("png", 0).image().width == 32, "PNG");
    auto held = Reader(base / "reference.sbin").at("cam0", 11).image();
    ok(held.pixels.data()[0] == 255 && held.stride == 34, "mapping lifetime");
#endif
#if SBIN_HAS_CLOUD
    for (auto id : {"lidar0", "lidar1"})
        for (int i = 0; i < 20; i++) {
            auto a = raw.at(id, i).cloud();
            for (auto reader : {arc, small}) {
                auto b = reader.at(id, i).cloud();
                ok(a.points.size == b.points.size &&
                       !std::memcmp(a.points.data(), b.points.data(), a.points.size),
                   "point bytes");
            }
        }
    ok(small.at("lidar1", 0).timebase.value() == u64(T - 10000), "Livox timebase");
    ok(mix.at("lidar0", 0).codec() == "cloud/raw" && mix.at("lidar0", 1).codec() == "shuffle+zstd",
       "mixed flags");
    auto c = mix.at("lidar0", 1).cloud();
    ok(c.point(2) == c.points.data() + 52, "row padding");
    rejects([&] { c.point(4); });
#endif
    ok(fut.get() == 397, "parallel scan");
    // Corrupt the first camera payload without changing IMU. Fast path must not read the camera.
    auto file = fs::current_path() / "bad-frame.test.sbin";
    fs::copy_file(base / "reference.sbin", file);
    {
        std::fstream io(file, std::ios::in | std::ios::out | std::ios::binary);
        io.seekg(64 + 128 + 64);
        u64 off = 0;
        for (unsigned j = 0; j < 8; j++)
            off |= u64(io.get()) << (8 * j);
        io.seekg(off);
        char v = char(io.get() ^ 1);
        io.seekp(off);
        io.put(v);
        io.close();
        Reader bad(file);
        ok(bad.at("imu0", 0).imu().t == T, "isolated IMU");
        rejects([&] { bad.at("cam0", 0).stored(); });
        rejects([&] { bad.verify(); });
    }
    fs::remove(file);
    std::cout << "OK: indexed replay, intervals, frame access, integrity\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
}
