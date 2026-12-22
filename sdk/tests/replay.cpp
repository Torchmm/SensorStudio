#include <slambin/replay.hpp>
#include <iostream>
#include <future>
#include <random>
#include <thread>
#include "../examples/entry.hpp"
using namespace slambin;
void test(bool ok) {
    if (!ok)
        throw std::runtime_error("cursor/replay test");
}
static int run(int argc, char **argv) try {
    test(argc == 2);
    auto p = std::filesystem::u8path(argv[1]);
    Reader db(p);
    auto a = db.query({"imu0"}, Order::Source), b = db.query({"imu0"});
    test(a.next()->ordinal == 0);
    test(b.next()->ordinal == 0);
    a.seekOrdinal(80);
    test(a.next()->ordinal == 80);
    auto r = b.next();
    b.seek(r->t);
    test(b.next()->t == r->t);
    test(b.previous()->t == r->t);
    b.cancel();
    test(!b.next());
    auto block = db.readImuBlock("imu0", 3, 20);
    test(block.size() == 20 && block.front().t == db.at("imu0", 3).t);
    auto x = Reader(p).query({"imu0"});
    test(x.next()->imu().accel[2] == 9.81);
    std::weak_ptr<const Byte> mapping;
    for (unsigned iteration = 0; iteration < 32; ++iteration) {
        {
            Reader local(p);
            auto x = local.query({"imu0"}, Order::Source);
            mapping = x.next()->stored().owner;
            x.cancel();
            test(!x.next() && !mapping.expired());
        }
        test(mapping.expired());
    }
    auto randomRead = [&](unsigned seed) {
        std::mt19937 rng(seed);
        auto c = db.query({"imu0"}, Order::Source);
        for (int i = 0; i < 2000; i++) {
            auto n = rng() % 397;
            auto expected = db.at("imu0", n);
            c.seekOrdinal(n);
            auto hit = c.next();
            test(hit && hit->imu().gyro == expected.imu().gyro && hit->t == expected.t);
        }
    };
    auto second = std::async(std::launch::async, randomRead, 17);
    randomRead(39);
    second.get();
    auto stats = replay(db.query({"imu0"}), {3, 2}, [](const Record &, const Payload &v) {
        test(std::holds_alternative<Imu>(v));
        return true;
    });
    auto clock = std::make_shared<Playback>(10);
    clock->pause();
    std::promise<void> first;
    auto ready = first.get_future();
    auto worker = std::async(std::launch::async, [&] {
        return replay(db.query({"imu0"}), {1, 2, 1024, clock}, [&](auto &, auto &) {
            first.set_value();
            return true;
        });
    });
    clock->step();
    auto one = ready.wait_for(std::chrono::seconds(3));
    clock->cancel();
    auto stopped = worker.get();
    test(one == std::future_status::ready && stopped.delivered == 1 && stopped.cancelled);
    bool rejected = false;
    try {
        replay(db.query({"imu0"}), {2, 2, 64}, [](auto &, auto &) { return true; });
    } catch (const std::exception &) {
        rejected = true;
    }
    test(rejected);
    test(stats.delivered == 397 && stats.peak <= 2 && !db.stats().images && !db.stats().clouds);
#if SBIN_HAS_CLOUD && SBIN_HAS_IMAGES
    std::vector<std::pair<std::string, u64>> seq;
    db.scan({}, [&](auto &v) {
        seq.emplace_back(v.channel().id, v.ordinal);
        return true;
    });
    for (unsigned n : {1, 2, 4, 6}) {
        size_t i = 0;
        auto report = replay(db.query({}), {n, 6}, [&](const Record &r, const Payload &) {
            test(seq.at(i++) == std::make_pair(r.channel().id, r.ordinal));
            return true;
        });
        test(i == seq.size() && report.peak <= 6);
        std::cout << n << " workers, " << report.delivered << " records, " << report.ms << " ms\n";
    }
    auto stop = replay(db.query({}), {3, 4}, [](auto &, auto &) { return false; });
    test(stop.delivered == 1 && stop.cancelled);
    auto seekable = db.query({"cam0", "lidar0"});
    auto time = db.at("cam0", 10).t;
    seekable.seek(time);
    auto slow = replay(seekable, {4, 2}, [&](auto &r, auto &) {
        test(r.t >= time && r.channel().kind != Kind::Imu);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    });
    test(slow.delivered == 45 && slow.peak == 2);
    auto before = db.stats();
    seekable.seek(db.at("cam0", 39).t);
    auto tail = replay(seekable, {2, 2}, [&](auto &r, auto &) {
        test(r.ordinal == 39 && r.channel().id == "cam0");
        return true;
    });
    test(tail.delivered == 1 && db.stats().imu == before.imu);
    bool threw = false;
    try {
        replay(db.query({}), {4, 4},
               [](auto &, auto &) -> bool { throw std::invalid_argument("consumer"); });
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    test(threw);
#endif
    return 0;
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
