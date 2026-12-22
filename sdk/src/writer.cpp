#include "slambin/writer.hpp"
#include "internal.hpp"
#include <algorithm>
#include <fstream>
#include <cerrno>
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
struct Output {
    std::ofstream f;
    fs::path volume;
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
    explicit Output(const fs::path &p) : volume(p.parent_path()) {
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
struct Row {
    Stamp stamp;
    u64 size;
    unsigned crc;
    unsigned flags;
};
struct Stream {
    std::string id;
    Kind kind;
    Json meta;
    fs::path spool;
    Output payload;
    std::vector<Row> rows;
    u64 bytes = 0, extra = 0;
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
    u64 reserveBytes;
    explicit Impl(fs::path p, std::function<bool()> fn, u64 reserve)
        : target(fs::absolute(p)), cancelled(std::move(fn)), reserveBytes(reserve) {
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
            put(b + 16, e.row);
            out.write(b, 24);
            sum = crc(b, 24, sum);
        }
        return sum;
    }
    void seal(const fs::path &path) {
        // Check before assembling. Payload spools are removed as each stream is copied.
        u64 largest = 0, indexBytes = 88 + 128 * streams.size();
        for (auto &s : streams) {
            largest = std::max(largest, s->bytes);
            indexBytes += 112 * s->rows.size() + s->extra;
        }
        auto available = fs::space(dir).available;
        check(available >= reserveBytes && available - reserveBytes >= indexBytes + largest,
              "insufficient disk space");
        Output out(path);
        Byte h[64] = "SLAMBIN";
        put(h + 8, 65537, 4);
        put(h + 12, 64, 4);
        put(h + 20, streams.size(), 4);
        put(h + 24, 64);
        Buf directory(128 * streams.size());
        put(h + 32, directory.size());
        out.write(h, 64);
        out.write(directory.data(), directory.size());
        // Source rows already have strictly increasing ordinals, including after slicing.
        u64 comparisons = 0;
        auto less = [&](Ref a, Ref b) {
            if (!(comparisons++ % 65536))
                poll();
            auto &x = *streams[a.slot];
            auto &y = *streams[b.slot];
            return std::tie(x.rows[a.row].stamp.t, x.id, a.row) <
                   std::tie(y.rows[b.row].stamp.t, y.id, b.row);
        };
        Buf block(1 << 20);
        for (unsigned i = 0; i < streams.size(); ++i) {
            poll();
            auto &s = *streams[i];
            auto d = directory.data() + 128 * i;
            std::memcpy(d, s.id.data(), s.id.size());
            put(d + 32, unsigned(s.kind), 4);
            put(d + 40, s.rows.size());
            put(d + 48, out.align());
            auto meta = s.meta.dump();
            check(meta.size() <= 64ull << 20, "metadata limit");
            put(d + 56, meta.size());
            auto m = (const Byte *)meta.data();
            out.write(m, meta.size());
            put(d + 104, crc(m, meta.size()), 4);
            u64 offset = out.align();
            put(d + 64, offset);
            put(d + 72, s.bytes);
            s.payload.close();
            std::ifstream file(s.spool, std::ios::binary);
            unsigned payloadCRC = 0;
            for (u64 left = s.bytes; left;) {
                poll();
                auto n = std::min<u64>(left, block.size());
                check(bool(file.read((char *)block.data(), n)), "read spool");
                out.write(block.data(), n);
                payloadCRC = crc(block.data(), n, payloadCRC);
                left -= n;
            }
            file.close();
            fs::remove(s.spool);
            put(d + 108, payloadCRC, 4);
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
                put(b + 32, offset);
                put(b + 40, r.size);
                offset += r.size;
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
            refs.insert(refs.end(), local.begin(), local.end());
        }
        poll();
        std::sort(refs.begin(), refs.end(), less);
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
    }
};
Writer::Writer(const fs::path &p, std::function<bool()> stop, u64 reserveBytes)
    : state(std::make_unique<Impl>(p, std::move(stop), reserveBytes)) {}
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
    check(bool(state), "writer closed");
    state->poll();
    auto &s = *state->streams.at(i);
    check((p || !n) && n <= max_frame && layout.is_object(), "invalid payload or layout");
    check((s.kind == Kind::Livox) == bool(stamp.timebase), "timebase");
    check(s.rows.empty() || stamp.ordinal > s.rows.back().stamp.ordinal, "non-increasing ordinal");
    if (s.kind == Kind::Imu) {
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
    s.payload.write(p, n);
    s.bytes += n;
    check(!shuffled || s.kind == Kind::PointCloud2 || s.kind == Kind::Livox,
          "invalid shuffle flag");
    s.rows.push_back({stamp, n, crc(p, n), shuffled ? 96u : 0u});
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
u64 Writer::finish() {
    auto impl = std::move(state);
    check(impl && !impl->streams.empty(), "writer closed or empty");
    check(std::any_of(impl->streams.begin(), impl->streams.end(),
                      [](auto &s) { return !s->rows.empty(); }),
          "empty output");
    auto file = impl->dir / "sealed";
    impl->seal(file);
    {
        Reader verify(file);
        verify.verifyInterruptible(true, impl->cancelled);
    }
    // Publish without replacing any pre-existing file, even if a competing job won the race.
    impl->poll();
#ifdef _WIN32
    check(MoveFileExW(file.c_str(), impl->target.c_str(), MOVEFILE_WRITE_THROUGH) != 0,
          "output commit failed (existing file or permissions)");
#else
    fs::create_hard_link(file, impl->target);
#endif
    return impl->refs.size();
}
} // namespace slambin
