#pragma once
#include "codecs.hpp"
#include <jxl/encode.h>
#include <future>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <random>
#include <numeric>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace studio {
namespace {
u64 processPeakBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        return counters.PeakWorkingSetSize;
#else
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF,&usage)==0) {
#ifdef __APPLE__
        return u64(usage.ru_maxrss);
#else
        return u64(usage.ru_maxrss)*1024;
#endif
    }
#endif
    return 0;
}
double processCpuMs() {
#ifdef _WIN32
    FILETIME created,exited,kernel,user;
    if (GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user)) {
        auto ticks = [](FILETIME t) {return (u64(t.dwHighDateTime)<<32) | t.dwLowDateTime;};
        return double(ticks(kernel)+ticks(user))/1e4;
    }
    return 0;
#else
    return double(std::clock()) * 1000. / CLOCKS_PER_SEC;
#endif
}
// Four independent frames from the same selected stream. Source I/O is serialized.
// Each group is released before the next group. No synthetic channels are produced.
void benchmarkTier(Source &s, const Topic &t, const Json &cfg, const Json &frames,
                   int d, ns seed, Json &summary, Progress progress) {
    using Clock = std::chrono::steady_clock;
    auto elapsed = [](Clock::time_point a) {
        return std::chrono::duration<double,std::milli>(Clock::now()-a).count();
    };
    if (frames.size()<4 || summary.at("successful")!=frames.size()) {
        summary["benchmark_skipped"]="requires four or more successful frames";
        return;
    }
    double workMs=0, cpu=0;
    vector<double> reads, fetches;
    std::mt19937_64 rng(seed);
    std::vector<size_t> rows(frames.size());
    std::iota(rows.begin(),rows.end(),0);
    std::shuffle(rows.begin(),rows.end(),rng);
    for (size_t first=0;first<rows.size();first+=4) {
        checkpoint(s.cancel);
        if (progress) progress("四任务并行试压 D"+to_string(d), first,rows.size());
        size_t end=std::min(rows.size(),first+4);
        vector<Frame> batch;
        u64 total=0;
        for(size_t k=first;k<end;++k) {
            const auto &entry=frames.at(rows[k]);
            total+=u64(entry.at("width").get<unsigned>())*entry.at("height").get<unsigned>()*4;
            total+=std::stoull(entry.at("source_bytes").get<string>());
            if(total>128ull*1024*1024) {
                summary["benchmark_skipped"]="four frame input budget 128 MiB";
                return;
            }
            auto fetch=Clock::now();
            batch.push_back(decode(s,t,std::stoull(entry.at("row").get<string>()),cfg));
            fetches.push_back(elapsed(fetch));
        }
        auto started=Clock::now();
        double cpuStart=processCpuMs();
        vector<std::future<Encoded>> workers;
        for(size_t k=0;k<batch.size();++k)
            workers.push_back(std::async(std::launch::async,[&,k,d]{
                checkpoint(s.cancel);
                return encodeImage(batch[k],d);
            }));
        vector<Encoded> packets;
        for(auto &w:workers) packets.push_back(w.get());
        workMs+=elapsed(started);
        cpu+=processCpuMs()-cpuStart;
        std::vector<unsigned> order(packets.size());
        std::iota(order.begin(),order.end(),0);
        std::shuffle(order.begin(),order.end(),rng);
        for(auto i:order) {
            checkpoint(s.cancel);
            auto start=Clock::now();
            auto &packet=packets[i];
            bool restore=packet.layout.at("mode")=="jpeg_restore";
            auto bytes=borrow(packet.data);
            if (restore) bytes=slambin::restoreJPEG(bytes,packet.layout);
            auto image=decodeImage(bytes,restore?batch[i].layout:packet.layout);
            require(image.width>0 && image.height>0,"empty benchmark image");
            reads.push_back(elapsed(start));
        }
    }
    std::sort(reads.begin(),reads.end());
    std::sort(fetches.begin(),fetches.end());
    summary["random_source_fetch_p95_ms"]=fetches[(95*fetches.size()+99)/100-1];
    summary["workers"]=4;
    summary["encode_verify_batch_ms"]=workMs;
    summary["encode_verify_cpu_ms"]=cpu;
    if (workMs>0) summary["four_worker_fps"]=1000.*frames.size()/workMs;
    summary["random_memory_decode_p50_ms"]=reads[(reads.size()-1)/2];
    summary["random_memory_decode_p95_ms"]=reads[(95*reads.size()+99)/100-1];
    auto peak=processPeakBytes();
    if (peak) summary["process_peak_mib"]=double(peak)/1048576.;
}
} // namespace
} // namespace studio
