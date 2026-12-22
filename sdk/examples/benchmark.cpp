#include "slambin/replay.hpp"
#include "entry.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <ctime>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif
using namespace slambin;
static double cpu() {
#ifdef _WIN32
    FILETIME start, end, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &start, &end, &k, &u))
        throw std::runtime_error("GetProcessTimes");
    auto ticks = [](FILETIME t) { return (u64(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return (ticks(k) + ticks(u)) * 1e-4;
#else
    return 1000. * std::clock() / CLOCKS_PER_SEC;
#endif
}
static int run(int argc, char **argv) try {
    if (argc < 3)
        return 2;
    auto workers = unsigned(std::stoul(argv[2]));
    auto opened = std::chrono::steady_clock::now();
    Reader reader(std::filesystem::u8path(argv[1]));
    auto last = std::chrono::steady_clock::now();
    std::vector<double> gaps;
    auto t0 = cpu();
    auto stats =
        replay(reader.query(std::vector<std::string>(argv + 3, argv + argc)),
               {workers, workers * 3}, [&](auto &, auto &) {
                   auto now = std::chrono::steady_clock::now();
                   gaps.push_back(std::chrono::duration<double, std::micro>(now - last).count());
                   last = now;
                   return true;
               });
    auto cpuMs = cpu() - t0;
    if (gaps.empty())
        return 3;
    auto i = gaps.begin() + ((gaps.size() * 95 + 99) / 100 - 1);
    std::nth_element(gaps.begin(), i, gaps.end());
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
        return 4;
    u64 rss = counters.PeakWorkingSetSize;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage))
        return 4;
    u64 rss = usage.ru_maxrss * 1024ull;
#endif
    auto s = reader.stats();
    std::cout << Json{{"workers", workers},
                      {"count", stats.delivered},
                      {"ms", stats.ms},
                      {"end_to_end_ms", std::chrono::duration<double, std::milli>(
                                            std::chrono::steady_clock::now() - opened)
                                            .count()},
                      {"stored_mib_s",
                       stats.ms > 0 ? s.storedBytes * 1000. / (1048576. * stats.ms) : 0.},
                      {"p95_gap_us", *i},
                      {"peak_rss", rss},
                      {"cpu_ms", cpuMs},
                      {"peak_reserved", stats.peakBytes},
                      {"records_s", stats.delivered * 1000. / stats.ms},
                      {"stored", s.storedBytes},
                      {"imu", s.imu},
                      {"images", s.images},
                      {"clouds", s.clouds}}
                     .dump()
              << std::endl;
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
