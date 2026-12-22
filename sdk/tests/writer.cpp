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
    std::cout << "PASS S02 S05\n";
    return 0;
} catch (std::exception &e) {
    std::cerr << e.what();
    return 1;
}
