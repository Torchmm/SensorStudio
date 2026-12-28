#include "slambin/writer.hpp"
#include "internal.hpp"
#include <algorithm>
#include <fstream>
#include <cerrno>
#include <cstdio>
#include <numeric>
#include <random>
#include <regex>
#include <zlib.h>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace slambin {
namespace fs = std::filesystem;
namespace {
void put(Byte *p, u64 value, int width = 8) {
    for (int i = 0; i < width; i++)
        p[i] = Byte(value >> (i * 8));
}
unsigned crc(const Byte *data, size_t n, unsigned seed = 0) {
    check(n <= UINT32_MAX, "CRC block size");
    return n ? crc32(seed, data, unsigned(n)) : seed;
}
struct FileTarget {
    fs::path volume;
    explicit FileTarget(const fs::path &p) : volume(p.parent_path()) {}
    [[noreturn]] void failed(const char *stage, size_t requested) const {
        bool full = errno == ENOSPC;
#ifdef _WIN32
        unsigned long code = 0;
        _get_doserrno(&code);
        full = full || code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL;
#endif
        std::error_code ec;
        auto space = fs::space(volume, ec);
        full = full || (!ec && space.available < requested);
        std::string msg = std::string(stage) + (full ? ": insufficient disk space (磁盘空间不足)"
                                                     : ": output I/O failed (写入失败)");
        if (!ec)
            msg += " available_bytes=" + std::to_string(space.available);
        throw std::runtime_error(msg);
    }
};
struct Output : FileTarget {
    std::ofstream f;
    explicit Output(const fs::path &p) : FileTarget(p) {
        f.exceptions(std::ios::badbit | std::ios::failbit);
        try {
            f.open(p, std::ios::binary);
        } catch (const std::ios_base::failure &) {
            failed("open", 1);
        }
    }
    void write(const Byte *data, size_t n) try {
        if (n)
            f.write((const char *)data, n);
    } catch (const std::ios_base::failure &) {
        failed("write", n);
    }
    void close() try { f.close(); } catch (const std::ios_base::failure &) {
        failed("flush", 1);
    }
    u64 align() {
        auto n = u64(f.tellp());
        Byte pad[8] = {};
        write(pad, (-n) & 7);
        return u64(f.tellp());
    }
};
// Retain a single handle from staging through assembly. On Windows T hints
// that dirty pages are short-lived and D removes the private spool on close.
// The published file always uses a separate, durable output handle.
struct Spool : FileTarget {
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    explicit Spool(const fs::path &p) : FileTarget(p) {
#ifdef _WIN32
        std::FILE *f = nullptr;
        _wfopen_s(&f, p.c_str(), L"w+bTD");
        file.reset(f);
#else
        file.reset(std::fopen(p.c_str(), "w+b"));
#endif
        if (!file)
            failed("open spool", 1);
    }
    void write(const Byte *p, size_t n) {
        if (n && std::fwrite(p, 1, n, file.get()) != n)
            failed("write spool", n);
    }
    void seek(u64 offset) {
        check(offset <= INT64_MAX, "spool offset");
#ifdef _WIN32
        auto status = _fseeki64(file.get(), static_cast<__int64>(offset), SEEK_SET);
#else
        auto status = ::fseeko(file.get(), static_cast<off_t>(offset), SEEK_SET);
#endif
        if (status)
            failed("seek spool", 1);
    }
    void rewindForRead() {
        if (std::fflush(file.get()))
            failed("flush spool", 1);
        seek(0);
    }
    void read(Byte *p, size_t n) {
        check(std::fread(p, 1, n, file.get()) == n, "read spool");
    }
    void close() {
        if (std::fclose(file.release()))
            failed("close spool", 1);
    }
};
struct Row {
    Stamp stamp;
    u64 size;
    unsigned crc;
    unsigned flags;
    u64 offset;
    unsigned chunk = 0;
};
struct Stream {
    std::string id;
    Kind kind;
    Json meta;
    fs::path spool;
    Spool payload;
    std::optional<Reader> source;
    std::vector<Row> rows;
    unsigned payloadCRC = 0;
    u64 bytes = 0, cursor = 0, extra = 0;
    Stream(std::string name, Kind k, Json m, fs::path p)
        : id(std::move(name)), kind(k), meta(std::move(m)), spool(p), payload(spool) {}
};
struct Ref {
    unsigned slot;
    u64 row;
};
} // namespace
struct Writer::Impl {
    fs::path target, dir;
    std::function<bool()> cancelled;
    std::vector<std::unique_ptr<Stream>> streams;
    std::vector<Ref> refs;
    u64 reserveBytes, chunkCount = 0;
    ChunkLimits limits;
    explicit Impl(fs::path p, std::function<bool()> fn, u64 reserve, ChunkLimits opts)
        : target(fs::absolute(p)), cancelled(std::move(fn)), reserveBytes(reserve), limits(opts) {
        check(limits.spanNs && limits.bytes, "zero chunk limit");
        check(!fs::exists(target), "output already exists");
        fs::create_directories(target.parent_path());
        dir = target.parent_path() / (".sbin-" + std::to_string(std::random_device{}()) + ".part");
        check(fs::create_directory(dir), "temporary directory");
    }
    ~Impl() {
        streams.clear();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void poll() { check(!cancelled || !cancelled(), "cancelled"); }
    unsigned index(Output &out, const std::vector<Ref> &entries) {
        unsigned sum = 0;
        Byte b[24] = {};
        size_t count = 0;
        for (auto e : entries) {
            if (!(count++ % 4096))
                poll();
            auto &row = streams[e.slot]->rows[e.row];
            put(b, row.stamp.t);
            put(b + 8, e.slot, 4);
            put(b + 12, row.chunk, 4);
            put(b + 16, e.row);
            out.write(b, 24);
            sum = crc(b, 24, sum);
        }
        return sum;
    }
    // Assign physical order without holding payloads in memory. A row's offset
    // initially addresses its spool and is replaced only after the copy.
    void seal(const fs::path &path, const SealProgress &progress) {
        if (progress)
            progress(SealStage::Sort, 0, 0);
        u64 bytes = 0;
        for (unsigned i = 0; i < streams.size(); ++i) {
            auto &s = *streams[i];
            if (!s.source)
                s.payload.rewindForRead();
            bytes += s.bytes;
            for (u64 j = 0; j < s.rows.size(); ++j) {
                if (!(j % 4096))
                    poll();
                refs.push_back({i, j});
            }
        }
        u64 comparisons = 0;
        auto less = [&](Ref a, Ref b) {
            if (!(comparisons++ % 65536))
                poll();
            auto &x = *streams[a.slot];
            auto &y = *streams[b.slot];
            return std::tie(x.rows[a.row].stamp.t, x.id, a.row) <
                   std::tie(y.rows[b.row].stamp.t, y.id, b.row);
        };
        std::sort(refs.begin(), refs.end(), less);
        std::vector<ChunkInfo> chunks;
        for (u64 i = 0; i < refs.size(); ++i) {
            if (!(i % 4096))
                poll();
            auto ref = refs[i];
            auto &r = streams[ref.slot]->rows[ref.row];
            ns t = r.stamp.t;
            if (chunks.empty() || limits.split(chunks.back().firstTime, t,
                                                chunks.back().bytes, r.size)) {
                check(chunks.size() < UINT32_MAX, "chunk count");
                chunks.push_back({t, t, i, 0, 0, 0, 0});
            }
            r.chunk = unsigned(chunks.size() - 1);
            auto &chunk = chunks.back();
            chunk.lastTime = t;
            ++chunk.count;
            chunk.bytes += r.size;
        }
        chunkCount = chunks.size();
        // All sensor spools coexist with the time-ordered output during assembly.
        u64 needed = 88 + 128 * streams.size() + disk::chunkHeader +
                     disk::chunkEntry * chunks.size() + 112 * refs.size() + bytes + ((-bytes) & 7);
        for (auto &s : streams) {
            auto n = s->meta.dump().size();
            check(n <= 64ull << 20, "metadata limit");
            needed += (n + 7) & ~u64(7);
        }
        auto available = fs::space(dir).available;
        check(available >= reserveBytes && available - reserveBytes >= needed,
              "insufficient disk space");
        Output out(path);
        Byte h[64] = "SLAMBIN";
        put(h + 8, disk::v12, 4);
        put(h + 12, 64, 4);
        put(h + 20, streams.size(), 4);
        put(h + 24, 64);
        Buf directory(128 * streams.size());
        put(h + 32, directory.size());
        out.write(h, 64);
        out.write(directory.data(), directory.size());
        for (unsigned i = 0; i < streams.size(); ++i) {
            poll();
            auto &s = *streams[i];
            auto d = directory.data() + 128 * i;
            std::memcpy(d, s.id.data(), s.id.size());
            put(d + 32, unsigned(s.kind), 4);
            put(d + 40, s.rows.size());
            put(d + 48, out.align());
            auto meta = s.meta.dump();
            put(d + 56, meta.size());
            auto m = (const Byte *)meta.data();
            out.write(m, meta.size());
            put(d + 72, s.bytes);
            put(d + 104, crc(m, meta.size()), 4);
            put(d + 108, s.payloadCRC, 4);
        }
        const u64 table = out.align();
        u64 position = table + disk::chunkHeader + chunks.size() * disk::chunkEntry;
        out.f.seekp(position);
        Buf block(1 << 20);
        if (progress)
            progress(SealStage::Blocks, 0, refs.size());
        for (auto &chunk : chunks) {
            chunk.offset = position;
            for (u64 j = chunk.firstIndex; j < chunk.firstIndex + chunk.count; ++j) {
                poll();
                auto ref = refs[j];
                auto &s = *streams[ref.slot];
                auto &r = s.rows[ref.row];
                if (s.source) {
                    // r.offset holds the original row until the destination offset is known.
                    auto b = s.source->at(s.id, r.offset).stored();
                    check(b.size == r.size, "linked record changed");
                    out.write(b.data(), b.size);
                    if (b.size && b.size < 4096)
                        chunk.crc = crc(b.data(), b.size, chunk.crc);
                } else {
                    if (s.cursor != r.offset)
                        s.payload.seek(r.offset);
                    s.cursor = r.offset + r.size;
                    for (u64 left = r.size; left;) {
                        poll();
                        auto n = std::min<u64>(left, block.size());
                        s.payload.read(block.data(), size_t(n));
                        out.write(block.data(), n);
                        if (r.size < 4096)
                            chunk.crc = crc(block.data(), n, chunk.crc);
                        left -= n;
                    }
                }
                r.offset = position;
                if (r.size >= 4096)
                    chunk.crc = crc32_combine(chunk.crc, r.crc, static_cast<z_off_t>(r.size));
                position += r.size;
                if (progress && (!((j + 1) % 64) || j + 1 == refs.size()))
                    progress(SealStage::Blocks, j + 1, refs.size());
            }
        }
        for (auto &s : streams) {
            s->payload.close();
#ifndef _WIN32
            fs::remove(s->spool);
#endif
        }
        if (progress)
            progress(SealStage::Index, 0, streams.size() + 1);
        out.f.seekp(table + disk::chunkHeader);
        unsigned tableCRC = 0;
        for (auto &chunk : chunks) {
            poll();
            Byte b[disk::chunkEntry] = {};
            put(b, chunk.firstTime);
            put(b + 8, chunk.lastTime);
            put(b + 16, chunk.firstIndex);
            put(b + 24, chunk.count);
            put(b + 32, chunk.offset);
            put(b + 40, chunk.bytes);
            put(b + 48, chunk.crc, 4);
            out.write(b, sizeof b);
            tableCRC = crc(b, sizeof b, tableCRC);
        }
        Byte head[disk::chunkHeader] = {};
        std::memcpy(head, disk::chunkMagic, 8);
        put(head + 8, limits.spanNs);
        put(head + 16, limits.bytes);
        put(head + 24, chunks.size());
        put(head + 32, bytes);
        put(head + 40, tableCRC, 4);
        put(head + 44, crc(head, 44), 4);
        out.f.seekp(table);
        out.write(head, sizeof head);
        out.f.seekp(position);
        for (unsigned i = 0; i < streams.size(); ++i) {
            auto &s = *streams[i];
            auto d = directory.data() + 128 * i;
            put(d + 64, table);
            put(d + 80, out.align());
            unsigned sourceCRC = 0;
            std::vector<Ref> local;
            local.reserve(s.rows.size());
            for (auto &r : s.rows) {
                if (!(local.size() % 4096))
                    poll();
                Byte b[64] = {};
                auto &t = r.stamp;
                put(b, t.ordinal);
                put(b + 8, t.t);
                put(b + 16, t.header.value_or(0));
                put(b + 24, t.record.value_or(0));
                put(b + 32, r.offset);
                put(b + 40, r.size);
                put(b + 48,
                    r.flags | 1 | (t.header ? 2 : 0) | (t.record ? 4 : 0) | (t.timebase ? 8 : 0),
                    4);
                put(b + 52, r.crc, 4);
                put(b + 56, t.timebase.value_or(0));
                out.write(b, 64);
                sourceCRC = crc(b, 64, sourceCRC);
                local.push_back({i, local.size()});
            }
            put(d + 112, sourceCRC, 4);
            put(d + 88, out.align());
            put(d + 96, s.rows.size());
            std::sort(local.begin(), local.end(), less);
            put(d + 116, index(out, local), 4);
            if (progress)
                progress(SealStage::Index, i + 1, streams.size() + 1);
        }
        poll();
        put(h + 40, out.align());
        put(h + 48, refs.size());
        put(h + 56, crc(directory.data(), directory.size()), 4);
        put(h + 60, crc(h, 60), 4);
        Byte tail[24] = "SBINEND";
        put(tail + 16, index(out, refs), 4);
        put(tail + 8, u64(out.f.tellp()) + 24);
        put(tail + 20, crc(tail, 20), 4);
        out.write(tail, 24);
        out.f.seekp(0);
        out.write(h, 64);
        out.write(directory.data(), directory.size());
        out.close();
        if (progress)
            progress(SealStage::Index, streams.size() + 1, streams.size() + 1);
    }
};
Writer::Writer(const fs::path &p, std::function<bool()> stop, u64 reserveBytes,
               ChunkLimits limits)
    : state(std::make_unique<Impl>(p, std::move(stop), reserveBytes, limits)) {}
Writer::~Writer() = default;
void Writer::cancel() noexcept { state.reset(); }
unsigned Writer::add(std::string id, Kind kind, Json meta) try {
    check(state && state->streams.size() < 4096, "closed writer or channel limit");
    static const std::regex pattern("[A-Za-z][A-Za-z0-9_]{0,30}");
    check(std::regex_match(id, pattern), "channel id");
    for (auto &s : state->streams)
        check(!std::equal(id.begin(), id.end(), s->id.begin(), s->id.end(),
                          [](char a, char b) { return std::tolower(a) == std::tolower(b); }),
              "duplicate channel");
    for (auto key : {"source_topic", "source_type", "source_encoding", "time_source", "clock_id"})
        check(meta.at(key).is_string(), "channel metadata");
    meta.erase("overrides");
    meta["layout"] = Json::object();
    unsigned slot = unsigned(state->streams.size());
    state->streams.push_back(
        std::make_unique<Stream>(id, kind, std::move(meta), state->dir / std::to_string(slot)));
    return slot;
} catch (...) {
    cancel();
    throw;
}
void Writer::append(unsigned i, Stamp stamp, const Byte *p, size_t n, const Json &layout,
                    bool shuffled) try {
    appendRow(i, stamp, p, n, layout, shuffled, nullptr);
} catch (...) {
    cancel();
    throw;
}
void Writer::linkStored(unsigned i, const Reader &source, u64 row, const Json &layout,
                        std::optional<u64> timebase) try {
    check(bool(state), "writer closed");
    auto &s = *state->streams.at(i);
    check(s.rows.empty() || (s.source && s.source->s_ == source.s_), "mixed source channel");
    if (!s.source)
        s.source = source;
    auto r = source.at(s.id, row);
    check(s.kind == r.channel().kind, "linked kind mismatch");
    appendRow(i, {r.ordinal, r.t, r.header_ns, r.record_ns, timebase ? timebase : r.timebase},
              nullptr, r.storedSize(), layout, (r.flags_ & 96) != 0, &r);
} catch (...) {
    cancel();
    throw;
}
void Writer::appendRow(unsigned i, Stamp stamp, const Byte *p, size_t n, const Json &layout,
                       bool shuffled, const Record *link) {
    check(bool(state), "writer closed");
    state->poll();
    auto &s = *state->streams.at(i);
    check(bool(s.source) == bool(link), "mixed source channel");
    check((link || p || !n) && n <= max_frame && layout.is_object(), "invalid payload or layout");
    check((s.kind == Kind::Livox) == bool(stamp.timebase), "timebase");
    check(s.rows.empty() || stamp.ordinal > s.rows.back().stamp.ordinal, "non-increasing ordinal");
    if (!link && s.kind == Kind::Imu) {
        Byte t[8];
        put(t, stamp.t);
        check(n == 56 && !memcmp(t, p, 8), "invalid IMU");
    }
    if (s.rows.empty())
        s.meta["layout"] = layout;
    else if (layout != s.meta.at("layout")) {
        Json delta = Json::object();
        auto &base = s.meta.at("layout");
        for (auto &item : layout.items())
            if (!base.contains(item.key()) || base.at(item.key()) != item.value())
                delta[item.key()] = item.value();
        for (auto &item : base.items())
            if (!layout.contains(item.key()))
                delta[item.key()] = nullptr;
        s.extra += delta.dump().size() + 8;
        check(s.extra <= 64ull << 20, "metadata limit");
        s.meta["overrides"][std::to_string(stamp.ordinal)] = std::move(delta);
    }
    if (!link)
        s.payload.write(p, n);
    auto checksum = link ? link->crc_ : crc(p, n);
    if (n)
        s.payloadCRC = !link && n < 4096
                           ? crc(p, n, s.payloadCRC)
                           : crc32_combine(s.payloadCRC, checksum, static_cast<z_off_t>(n));
    check(!shuffled || s.kind == Kind::PointCloud2 || s.kind == Kind::Livox,
          "invalid shuffle flag");
    s.rows.push_back({stamp, n, checksum, shuffled ? 96u : 0u, link ? link->row : s.bytes});
    s.bytes += n;
}
void Writer::resolveImageTrial(unsigned slot, const std::string &fallback, int distance) try {
    check(bool(state), "writer closed");
    state->poll();
    auto &stream = state->streams.at(slot);
    auto &s = *stream;
    check(!s.source && s.kind == Kind::Jxl && distance >= 0 && distance <= 3 &&
              !s.meta.contains("trial_bytes"), "invalid image trial");
    s.meta["trial_bytes"] = std::to_string(s.bytes);
    s.meta["fallback"] = fallback;
    if (fallback.empty()) {
        if (distance)
            s.meta["losses"].push_back("JPEG XL D" + std::to_string(distance));
        return;
    }
    s.payload.close();
    s.meta.erase("overrides");
    s.meta["layout"] = Json::object();
    stream = std::make_unique<Stream>(s.id, Kind::Image, std::move(s.meta), s.spool);
} catch (...) {
    cancel();
    throw;
}
void Writer::appendStored(unsigned i, const Record &r) try {
    check(state && state->streams.at(i)->kind == r.channel().kind, "stored kind mismatch");
    auto b = r.stored();
    append(i, {r.ordinal, r.t, r.header_ns, r.record_ns, r.timebase}, b.data(), b.size, r.layout(),
           r.codec() == "shuffle+zstd");
} catch (...) {
    cancel();
    throw;
}
u64 Writer::finish() { return finishWithProgress({}); }
u64 Writer::finishWithProgress(const SealProgress &progress) {
    auto impl = std::move(state);
    check(impl && !impl->streams.empty(), "writer closed or empty");
    check(std::any_of(impl->streams.begin(), impl->streams.end(),
                      [](auto &s) { return !s->rows.empty(); }),
          "empty output");
    auto file = impl->dir / "sealed";
    impl->seal(file, progress);
    impl->poll();
    if (progress)
        progress(SealStage::CheckIndex, 0, 0);
    {
        Reader verify(file);
        verify.verifyImpl(true, impl->cancelled, [&](u64 done, u64 total) {
            if (progress)
                progress(SealStage::Decode, done, total);
        });
    }
    if (progress)
        progress(SealStage::Publish, 0, 0);
    // Publish without replacing any pre-existing file, even if a competing job won the race.
    impl->poll();
#ifdef _WIN32
    check(MoveFileExW(file.c_str(), impl->target.c_str(), MOVEFILE_WRITE_THROUGH) != 0,
          "output commit failed (existing file or permissions)");
#else
    fs::create_hard_link(file, impl->target);
#endif
    sealedChunks = impl->chunkCount;
    return impl->refs.size();
}
} // namespace slambin
