#include "internal.hpp"
#include "workers.hpp"
#include <algorithm>
#include <atomic>
#include <tuple>
#include <mutex>
#include <unordered_map>
#include <zlib.h>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace slambin {
namespace {
static_assert(sizeof(void *) == 8 && sizeof(double) == 8 && std::numeric_limits<double>::is_iec559,
              "64-bit IEEE754 target required");
struct Map {
    const Byte *data = nullptr;
    u64 size = 0;
    // Index records use the stable full-file mapping. Large payloads use separately
    // owned windows so a scan cannot retain all touched pages in the working set.
    static constexpr u64 windowBytes = 16ull << 20;
    struct Window {
        u64 start = 0, end = 0;
        std::shared_ptr<const Byte> base;
    };
    mutable std::mutex guard;
    mutable std::array<Window, 8> cache{};
#ifdef _WIN32
    HANDLE mapping = nullptr;
#else
    int descriptor = -1;
#endif
    Map(const Map &) = delete;
    Map &operator=(const Map &) = delete;
    explicit Map(const std::filesystem::path &path) {
#ifdef _WIN32
        auto h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        check(h != INVALID_HANDLE_VALUE, "open");
        LARGE_INTEGER n{};
        if (GetFileSizeEx(h, &n) && n.QuadPart >= 88) {
            size = n.QuadPart;
            auto m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
            if (m) {
                data = static_cast<const Byte *>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0));
                if (data)
                    mapping = m;
                else
                    CloseHandle(m);
            }
        }
        CloseHandle(h);
#else
        int fd = open(path.c_str(), O_RDONLY);
        check(fd >= 0, "open " + path.string());
        struct stat st{};
        if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 88) {
            size = st.st_size;
            void *p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (p != MAP_FAILED)
                data = static_cast<const Byte *>(p);
        }
        if (data)
            descriptor = fd;
        else
            close(fd);
#endif
        check(data != nullptr, "cannot map file or truncated file");
    }
    Bytes payload(u64 at, u64 n) const {
        check(at <= size && n <= size - at, "payload view bounds");
        std::lock_guard<std::mutex> lock(guard);
        for (auto i = cache.begin(); i != cache.end(); ++i) {
            if (i->base && at >= i->start && at + n <= i->end) {
                if (i != cache.begin())
                    std::rotate(cache.begin(), i, i + 1);
                auto &v = cache.front();
                return {std::shared_ptr<const Byte>(v.base, v.base.get() + (at - v.start)), n};
            }
        }
        // 64 KiB alignment covers Windows allocation granularity and Linux pages.
        const auto begin = at & ~u64(65535);
        const auto len = std::min(size - begin, std::max(windowBytes, at - begin + n));
#ifdef _WIN32
        auto addr = static_cast<const Byte *>(
            MapViewOfFile(mapping, FILE_MAP_READ, DWORD(begin >> 32), DWORD(begin), SIZE_T(len)));
        check(addr, "map payload window");
        std::shared_ptr<const Byte> base(addr, [](const Byte *p) { UnmapViewOfFile(p); });
#else
        auto addr = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, descriptor, off_t(begin));
        check(addr != MAP_FAILED, "map payload window");
        std::shared_ptr<const Byte> base(static_cast<const Byte *>(addr), [len](const Byte *p) {
            munmap(const_cast<Byte *>(p), len);
        });
#endif
        if (len <= windowBytes) {
            std::rotate(cache.begin(), cache.end() - 1, cache.end());
            cache.front() = {begin, begin + len, base};
        }
        return {std::shared_ptr<const Byte>(base, base.get() + (at - begin)), n};
    }
    ~Map() {
#ifdef _WIN32
        UnmapViewOfFile(data);
        CloseHandle(mapping);
#else
        munmap(const_cast<Byte *>(data), size);
        close(descriptor);
#endif
    }
};
unsigned u32(const Byte *p) {
    return unsigned(p[0]) | unsigned(p[1]) << 8 | unsigned(p[2]) << 16 | unsigned(p[3]) << 24;
}
u64 le(const Byte *p) { return u32(p) | (u64(u32(p + 4)) << 32); }
template <class T> T bits(const Byte *p) {
    auto b = le(p);
    T v;
    static_assert(sizeof(v) == 8);
    std::memcpy(&v, &b, 8);
    return v;
}
ns timeAt(const Byte *p) { return bits<ns>(p); }
void verifyCrc(const Byte *p, u64 n, unsigned want) {
    uLong c = 0;
    while (n) {
        auto part = static_cast<unsigned>(std::min<u64>(1u << 25, n));
        c = crc32(c, p, part);
        p += part;
        n -= part;
    }
    check(c == want, "CRC mismatch");
}
struct Region {
    u64 data, size, source, local;
    const Byte *entry;
};
bool lessRecord(const Record &a, const Record &b) {
    return std::tie(a.t, a.channel().id, a.ordinal) < std::tie(b.t, b.channel().id, b.ordinal);
}
} // namespace
struct State {
    mutable std::atomic<u64> imu{0}, images{0}, clouds{0}, storedBytes{0};
    Map file;
    std::vector<Channel> channels;
    std::unordered_map<std::string, unsigned> ids;
    std::vector<Region> regions;
    u64 global = 0, total = 0;
    bool chunked = false;
    u64 table = 0, chunkCount = 0, dataStart = 0, dataBytes = 0;
    ChunkLimits limits;
    ChunkInfo chunk(u64 i) const {
        check(i < chunkCount, "chunk index");
        auto p = file.data + table + disk::chunkHeader + disk::chunkEntry * i;
        return {timeAt(p), timeAt(p + 8), le(p + 16), le(p + 24), le(p + 32),
                le(p + 40), u32(p + 48)};
    }
    void checkTime(const Byte *p, const Record &r, std::optional<u64> globalRow = {}) const {
        check(timeAt(p) == r.t, "wrong time reference");
        auto id = u32(p + 12);
        if (!chunked) {
            check(!id, "reserved time field");
            return;
        }
        auto c = chunk(id);
        check(c.firstTime <= r.t && r.t <= c.lastTime &&
                  r.storedOffset() >= c.offset && r.storedOffset() <= c.offset + c.bytes &&
                  r.storedSize() <= c.offset + c.bytes - r.storedOffset(), "chunk reference");
        if (globalRow)
            check(*globalRow >= c.firstIndex && *globalRow - c.firstIndex < c.count,
                  "global chunk reference");
    }
    explicit State(const std::filesystem::path &path) : file(path) {
        auto h = file.data;
        auto tail = h + file.size - 24;
        chunked = u32(h + 8) == disk::v12;
        check(!std::memcmp(h, "SLAMBIN", 8) && (chunked || u32(h + 8) == disk::v11) &&
                  le(h + 12) == 64, "expected SlamBin 1.1 or 1.2");
        check(std::memcmp(tail, "SBINEND", 8) == 0 && le(tail + 8) == file.size, "footer");
        verifyCrc(h, 60, u32(h + 60));
        verifyCrc(tail, 20, u32(tail + 20));
        unsigned count = u32(h + 20);
        u64 limit = file.size - 24, cur = 64, metaBytes = 0, payloadSum = 0;
        auto take = [&](u64 offset, u64 n) {
            check(offset == ((cur + 7) & ~u64(7)) && offset <= limit && n <= limit - offset,
                  "section bounds");
            for (; cur < offset; ++cur)
                check(h[cur] == 0, "padding");
            cur = offset + n;
        };
        check(count && count <= 4096 && le(h + 32) == 128ull * count, "directory length");
        take(le(h + 24), 128ull * count);
        verifyCrc(h + 64, 128ull * count, u32(h + 56));
        std::unordered_map<std::string, bool> seen;
        for (unsigned i = 0; i < count; ++i) {
            auto d = h + 64 + i * 128;
            unsigned n = 0;
            std::string key;
            while (n < 32 && d[n]) {
                unsigned ch = d[n];
                if (ch >= 'A' && ch <= 'Z')
                    ch += 32;
                check((ch >= 'a' && ch <= 'z') || (n && ((ch >= '0' && ch <= '9') || ch == '_')),
                      "channel name");
                key.push_back(char(ch));
                ++n;
            }
            check(n && n < 32 && seen.emplace(key, true).second, "duplicate or invalid channel");
            for (auto j = n; j < 32; j++)
                check(!d[j], "channel padding");
            std::string id(reinterpret_cast<const char *>(d), n);
            unsigned kind = u32(d + 32);
            check(((kind >= 1 && kind <= 4) || kind == 6) && !u32(d + 36) && !le(d + 120),
                  "channel kind or flags");
            u64 rows = le(d + 40), mo = le(d + 48), ml = le(d + 56);
            Region r{le(d + 64), le(d + 72), le(d + 80), le(d + 88), d};
            check(rows == le(d + 96), "index count");
            take(mo, ml);
            if (chunked) {
                if (!i)
                    table = r.data;
                check(r.data == table && r.size <= limit - payloadSum &&
                          rows <= limit / 112 - total, "chunk directory bounds");
                payloadSum += r.size;
            } else {
                take(r.data, r.size);
                take(r.source, product(rows, 64, limit));
                take(r.local, product(rows, 24, limit));
            }
            if (kind == 1)
                check(r.size == rows * 56, "IMU region");
            check(ml <= (64ull << 20) && (metaBytes += ml) <= (128ull << 20), "metadata limit");
            verifyCrc(h + mo, ml, u32(d + 104));
            // The callback DOM builder repeatedly scans large override tables.
            // Preflight resource limits without allocating a tree, then use the linear parser.
            Json meta;
            try {
                unsigned depth = 0, separators = 0;
                bool quoted = false;
                for (u64 j = 0; j < ml; ++j) {
                    Byte ch = h[mo + j];
                    if (quoted && ch == '\\') {
                        ++j;
                        continue;
                    }
                    if (ch == '"')
                        quoted = !quoted;
                    if (quoted)
                        continue;
                    if (ch == '[' || ch == '{')
                        check(++depth < 64, "metadata nesting");
                    if (ch == ']' || ch == '}') {
                        check(depth > 0, "invalid nesting");
                        --depth;
                    }
                    if (ch == ',' || ch == ':')
                        check(++separators <= 4000000, "metadata element limit");
                }
                meta = Json::parse(h + mo, h + mo + ml);
            } catch (const std::exception &error) {
                throw std::runtime_error(id + " metadata at " + std::to_string(mo) + ": " +
                                         error.what());
            }
            check(meta.at("layout").is_object() && meta.at("clock_id").is_string(), "metadata");
            channels.push_back({id, Kind(kind), rows, std::move(meta)});
            regions.push_back(r);
            ids.emplace(id, i);
            total += rows;
        }
        if (chunked) {
            take(table, disk::chunkHeader);
            auto b = h + table;
            check(!std::memcmp(b, disk::chunkMagic, 8), "chunk magic");
            verifyCrc(b, 44, u32(b + 44));
            limits = {le(b + 8), le(b + 16)};
            chunkCount = le(b + 24);
            dataBytes = le(b + 32);
            check(limits.spanNs && limits.bytes && chunkCount && chunkCount <= UINT32_MAX &&
                      chunkCount <= total && dataBytes == payloadSum, "chunk header");
            auto length = product(chunkCount, disk::chunkEntry, limit);
            take(table + disk::chunkHeader, length);
            verifyCrc(b + disk::chunkHeader, length, u32(b + 40));
            dataStart = cur;
            take(dataStart, dataBytes);
            u64 next = 0, pos = dataStart;
            ns last = INT64_MIN;
            for (u64 i = 0; i < chunkCount; ++i) {
                auto c = chunk(i);
                check(!u32(b + disk::chunkHeader + disk::chunkEntry * i + 52) &&
                          c.firstIndex == next && c.count && c.count <= total - next &&
                          c.offset == pos && c.bytes <= cur - pos &&
                          (c.bytes <= limits.bytes || c.count == 1) && last <= c.firstTime &&
                          c.firstTime <= c.lastTime &&
                          u64(c.lastTime) - u64(c.firstTime) < limits.spanNs, "chunk bounds/order");
                last = c.lastTime;
                next += c.count;
                pos += c.bytes;
            }
            check(next == total && pos == cur, "chunk coverage");
            for (unsigned i = 0; i < count; ++i) {
                auto &r = regions[i];
                auto rows = channels[i].count;
                take(r.source, product(rows, 64, limit));
                take(r.local, product(rows, 24, limit));
            }
        }
        global = le(h + 40);
        take(global, product(total, 24, limit));
        check(cur == limit && total == le(h + 48), "global count");
    }
};
Reader::Reader(const std::filesystem::path &p) : s_(std::make_shared<State>(p)) {}
std::string Reader::format() const { return s_->chunked ? "slambin.v1.2" : "slambin.v1.1"; }
std::optional<ChunkLimits> Reader::chunkLimits() const {
    if (!s_->chunked)
        return {};
    return s_->limits;
}
u64 Reader::chunkCount() const { return s_->chunkCount; }
ChunkInfo Reader::chunk(u64 index) const { return s_->chunk(index); }
u64 Reader::lowerBoundChunk(ns t) const {
    u64 lo = 0, hi = chunkCount();
    while (lo < hi) {
        auto mid = lo + (hi - lo) / 2;
        if (chunk(mid).lastTime < t)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}
const std::vector<Channel> &Reader::channels() const { return s_->channels; }
unsigned Reader::slot(const std::string &id) const { return s_->ids.at(id); }
const Channel &Record::channel() const { return state_->channels[slot_]; }
Json Record::layout() const {
    const auto &m = channel().meta;
    auto result = m.at("layout");
    if (m.contains("overrides")) {
        const auto &o = m.at("overrides");
        auto i = o.find(std::to_string(ordinal));
        if (i != o.end())
            result.update(*i);
    }
    return result;
}
std::string Record::codec() const {
    switch (channel().kind) {
    case Kind::Imu:
        return "imu/raw";
    case Kind::Image:
        return layout().at("codec").get<std::string>();
    case Kind::Jxl:
        return "jxl/" + layout().at("mode").get<std::string>();
    default:
        return (flags_ & 96) ? "shuffle+zstd" : "cloud/raw";
    }
}
Record Reader::load(unsigned k, u64 j) const {
    auto &c = s_->channels.at(k);
    auto &r = s_->regions[k];
    check(j < c.count, "row outside channel");
    auto p = s_->file.data + r.source + 64 * j;
    Record x;
    x.state_ = s_;
    x.slot_ = k;
    x.row = j;
    x.ordinal = le(p);
    x.t = timeAt(p + 8);
    auto f = x.flags_ = u32(p + 48);
    bool cloud = c.kind == Kind::Livox || c.kind == Kind::PointCloud2;
    check((f & 1) && !(f & ~111u) && ((f & 96) == 0 || (cloud && (f & 96) == 96)) &&
              bool(f & 8) == (c.kind == Kind::Livox),
          "illegal encoding flags");
    if (f & 2)
        x.header_ns = timeAt(p + 16);
    else
        check(!le(p + 16), "header time");
    if (f & 4)
        x.record_ns = timeAt(p + 24);
    else
        check(!le(p + 24), "record time");
    if (f & 8)
        x.timebase = le(p + 56);
    else
        check(!le(p + 56), "timebase");
    x.pos_ = le(p + 32);
    x.len_ = le(p + 40);
    x.crc_ = u32(p + 52);
    auto start = s_->chunked ? s_->dataStart : r.data;
    auto end = start + (s_->chunked ? s_->dataBytes : r.size);
    check(x.pos_ >= start && x.pos_ <= end && x.len_ <= end - x.pos_ && x.len_ <= max_frame,
          "record bounds");
    if (c.kind == Kind::Imu)
        check(x.len_ == 56 && (s_->chunked || x.pos_ == r.data + j * 56), "IMU offset");
    return x;
}
Record Reader::at(const std::string &id, u64 j) const { return load(slot(id), j); }
Record Reader::atOrdinal(const std::string &id, u64 ord) const {
    auto k = slot(id);
    u64 a = 0, b = channels()[k].count;
    while (a < b) {
        u64 m = a + (b - a) / 2;
        if (le(s_->file.data + s_->regions[k].source + m * 64) < ord)
            a = m + 1;
        else
            b = m;
    }
    check(a < channels()[k].count, "ordinal absent");
    auto r = load(k, a);
    check(r.ordinal == ord, "ordinal absent");
    return r;
}
Bytes Record::stored() const {
    auto &file = state_->file;
    try {
        auto bytes = file.size > (256ull << 20) && len_
                         ? file.payload(pos_, len_)
                         : Bytes{std::shared_ptr<const Byte>(state_, file.data + pos_), len_};
        verifyCrc(bytes.data(), bytes.size, crc_);
        state_->storedBytes += len_;
        return bytes;
    } catch (const std::exception &e) {
        throw std::runtime_error(channel().id + " row " + std::to_string(row) + " payload at " +
                                 std::to_string(pos_) + ": " + e.what());
    }
}
void Record::countDecode() const {
    auto k = channel().kind;
    if (k == Kind::Imu)
        ++state_->imu;
    else if (k == Kind::Image || k == Kind::Jxl)
        ++state_->images;
    else
        ++state_->clouds;
}
Stats Reader::stats() const {
    return {s_->imu.load(), s_->images.load(), s_->clouds.load(), s_->storedBytes.load()};
}
Imu Record::imu() const { return decodeImu(stored()); }
Imu Record::decodeImu(const Bytes &b) const {
    countDecode();
    check(channel().kind == Kind::Imu, "not IMU");
    auto p = b.data();
    check(timeAt(p) == t, "IMU timestamp");
    Imu v{t, {}, {}};
    for (unsigned k = 0; k < 3; k++) {
        v.accel[k] = bits<double>(p + 8 + 8 * k);
        v.gyro[k] = bits<double>(p + 32 + 8 * k);
    }
    return v;
}
void Reader::scan(const std::vector<std::string> &ids,
                  const std::function<bool(const Record &)> &visit, ns start,
                  std::optional<ns> end) const {
    auto cursor = query(ids, Order::Time, start, end);
    while (auto r = cursor.next())
        if (!visit(*r))
            break;
}
Cursor Reader::query(const std::vector<std::string> &ids, Order order, ns start,
                     std::optional<ns> end) const {
    return Cursor(*this, ids, order, start, end);
}
Cursor::Cursor(Reader reader, const std::vector<std::string> &ids, Order order, ns begin,
               std::optional<ns> end)
    : db(std::move(reader)), enabled(db.channels().size(), ids.empty()), local(ids.size() == 1),
      source(order == Order::Source), start(begin), until(end) {
    check(!end || begin <= *end, "invalid interval");
    check(!source || local, "source order requires one channel");
    for (auto &id : ids)
        enabled[slot = db.slot(id)] = true;
    const Json *domain = nullptr;
    for (unsigned i = 0; i < enabled.size(); ++i)
        if (enabled[i]) {
            auto &clock = db.channels()[i].meta.at("clock_id");
            check(!domain || (*domain == clock && !clock.get_ref<const std::string &>().empty()),
                  "incompatible clock domains");
            domain = &clock;
        }
    auto &s = *db.s_;
    index = s.file.data + (local ? s.regions[slot].local : s.global);
    limit = local ? s.channels[slot].count : s.total;
    if (!source) {
        if (end) {
            seek(*end);
            limit = pos;
        }
        seek(start);
        first = pos;
    }
}
void Cursor::seek(ns t) {
    check(!source, "use seekOrdinal for source order");
    pos = first;
    auto hi = limit;
    while (pos < hi) {
        auto mid = pos + (hi - pos) / 2;
        if (timeAt(index + 24 * mid) < t)
            pos = mid + 1;
        else
            hi = mid;
    }
}
void Cursor::seekOrdinal(u64 n) {
    check(source, "seekOrdinal requires source order");
    pos = db.atOrdinal(db.channels()[slot].id, n).row;
}
std::optional<Record> Cursor::lookup(u64 i) const {
    if (source) {
        auto r = db.load(slot, i);
        if (r.t >= start && (!until || r.t < *until))
            return r;
        return {};
    }
    auto p = index + 24 * i;
    auto k = u32(p + 8);
    check(k < enabled.size() && (!local || slot == k), "time index");
    if (!enabled[k])
        return {};
    auto r = db.load(k, le(p + 16));
    db.s_->checkTime(p, r, local ? std::optional<u64>{} : std::optional<u64>{i});
    return r;
}
std::optional<Record> Cursor::next() {
    while (!cancelled && pos < limit)
        if (auto r = lookup(pos++))
            return r;
    return {};
}
std::optional<Record> Cursor::previous() {
    while (!cancelled && pos > first)
        if (auto r = lookup(--pos))
            return r;
    return {};
}
bool Cursor::end() const {
    auto copy = *this;
    return !copy.next();
}
Capabilities Reader::capabilities() {
    Capabilities result{};
#if SBIN_HAS_IMAGES
    result.images = true;
#endif
#if SBIN_HAS_CLOUD
    result.cloud = true;
#endif
    return result;
}
std::vector<Imu> Reader::readImuBlock(const std::string &id, u64 first, u64 n) const {
    auto k = slot(id);
    auto &c = channels()[k];
    check(c.kind == Kind::Imu && first <= c.count && n <= c.count - first, "IMU range");
    product(n, sizeof(Imu));
    std::vector<Imu> out;
    out.reserve(n);
    for (u64 i = 0; i < n; ++i)
        out.push_back(load(k, first + i).imu());
    return out;
}
void Reader::verifyFull() const { verifyInterruptible(true, {}); }
void Reader::verify() const { verifyInterruptible(false, {}); }
void Reader::verifyInterruptible(bool full, const std::function<bool()> &stop) const {
    verifyImpl(full, stop, {});
}
void Reader::verifyImpl(bool full, const std::function<bool()> &stop,
                        const std::function<void(u64, u64)> &progress) const {
    auto poll = [&] {
        if (stop)
            check(!stop(), "cancelled");
    };
    poll();
    // Keep the CRC-checked view alive until its decoder finishes. No second file pass.
    // Progress and cancellation callbacks run only on the calling thread.
    constexpr u64 budget = 256ull << 20;
    const auto workers = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
    std::unique_ptr<detail::Workers<void>> pool;
    struct Pending {
        u64 bytes;
        std::future<void> result;
    };
    std::deque<Pending> pending;
    u64 reserved = 0, done = 0;
    auto completed = [&] {
        ++done;
        if (progress && (!(done % 32) || done == s_->total))
            progress(done, s_->total);
    };
    auto consume = [&] {
        poll();
        pending.front().result.get();
        reserved -= pending.front().bytes;
        pending.pop_front();
        completed();
    };
    auto verifyRecord = [&](const Record &r, const Bytes &bytes) {
        if (!full)
            return;
        if (r.channel().kind == Kind::Imu) {
            r.decodeImu(bytes);
            completed();
            return;
        }
        auto decode = [r, bytes] {
            const auto &c = r.channel();
            try {
                switch (c.kind) {
#if SBIN_HAS_IMAGES
                case Kind::Image:
                case Kind::Jxl:
                    r.decodePixels(bytes);
                    break;
#endif
#if SBIN_HAS_CLOUD
                case Kind::Livox:
                case Kind::PointCloud2:
                    r.decodeCloud(bytes);
                    break;
#endif
                default:
                    check(false, "decoder disabled: " + c.id);
                }
            } catch (const std::exception &e) {
                throw std::runtime_error(c.id + " ordinal " + std::to_string(r.ordinal) +
                                         " payload at " + std::to_string(r.pos_) + ": " + e.what());
            }
        };
        // Unknown dimensions and large frames get exclusive access. The actual
        // decoder remains authoritative for format validation and error context.
        u64 cost = budget + 1;
        try {
            cost = detail::estimate(r);
        } catch (const std::exception &) {
            // Invalid sizing metadata must still reach the checked decoder.
        }
        while (!pending.empty() && (pending.size() >= workers * 2 || cost > budget - reserved))
            consume();
        if (workers == 1 || cost > budget) {
            decode();
            completed();
        } else {
            if (!pool)
                pool = std::make_unique<detail::Workers<void>>(workers);
            pending.push_back({cost, pool->submit(std::move(decode))});
            reserved += cost;
        }
    };
    auto h = s_->file.data;
    auto index = [&](u64 offset, u64 n, int only) {
        std::optional<Record> last;
        for (u64 i = 0; i < n; i++) {
            if (!(i % 4096))
                poll();
            auto p = h + offset + i * 24;
            auto k = u32(p + 8);
            check(only < 0 || k == unsigned(only), "index slot");
            auto r = load(k, le(p + 16));
            check(r.t == timeAt(p) && (!last || lessRecord(*last, r)), "index order");
            s_->checkTime(p, r, only < 0 ? std::optional<u64>{i} : std::optional<u64>{});
            last = std::move(r);
        }
    };
    for (unsigned k = 0; k < channels().size(); k++) {
        auto &r = s_->regions[k];
        auto n = channels()[k].count;
        poll();
        unsigned payloadCrc = 0;
        verifyCrc(h + r.source, n * 64, u32(r.entry + 112));
        verifyCrc(h + r.local, n * 24, u32(r.entry + 116));
        u64 used = 0, prev = 0;
        for (u64 j = 0; j < n; ++j) {
            poll();
            auto x = load(k, j);
            check((!j || prev < x.ordinal) && x.len_ <= r.size - used &&
                      (s_->chunked || r.data + used == x.pos_), "source order");
            // In 1.2 the global pass verifies bytes in disk order. The channel
            // checksum still covers the concatenation in original ordinal order.
            if (!s_->chunked) {
                auto bytes = x.stored();
                if (channels()[k].kind == Kind::Imu)
                    check(timeAt(bytes.data()) == x.t, "IMU timestamp");
                verifyRecord(x, bytes);
            }
            if (x.len_)
                payloadCrc = crc32_combine(payloadCrc, x.crc_, static_cast<z_off_t>(x.len_));
            used += x.len_;
            prev = x.ordinal;
        }
        check(used == r.size, "payload size");
        check(payloadCrc == u32(r.entry + 108),
              channels()[k].id + " payload CRC mismatch at " + std::to_string(r.data));
        index(r.local, n, int(k));
    }
    verifyCrc(h + s_->global, 24 * s_->total, u32(h + s_->file.size - 8));
    index(s_->global, s_->total, -1);
    if (progress && s_->chunked)
        progress(0, s_->total);
    for (u64 i = 0; i < chunkCount(); ++i) {
        auto c = chunk(i);
        u64 offset = c.offset;
        unsigned sum = 0;
        for (u64 j = 0; j < c.count; ++j) {
            poll();
            auto p = h + s_->global + (c.firstIndex + j) * 24;
            auto r = load(u32(p + 8), le(p + 16));
            check(r.pos_ == offset && (j || r.t == c.firstTime) &&
                      (j + 1 != c.count || r.t == c.lastTime), "chunk payload order");
            if (!j && i) {
                auto prev = chunk(i - 1);
                check(s_->limits.split(prev.firstTime, r.t, prev.bytes, r.len_),
                      "unexpected chunk split");
            }
            auto b = r.stored();
            if (r.channel().kind == Kind::Imu)
                check(timeAt(b.data()) == r.t, "IMU timestamp");
            if (b.size >= 4096)
                sum = crc32_combine(sum, r.crc_, static_cast<z_off_t>(b.size));
            else if (b.size)
                sum = crc32(sum, b.data(), unsigned(b.size));
            verifyRecord(r, b);
            offset += b.size;
        }
        check(offset == c.offset + c.bytes && sum == c.crc,
              "chunk " + std::to_string(i) + " payload CRC or coverage");
    }
    while (!pending.empty())
        consume();
    check(!full || done == s_->total, "incomplete semantic verification");
    poll();
}
} // namespace slambin

namespace slambin {
std::optional<Record> Reader::nearest(const std::string &id, ns t, ns tolerance) const {
    check(tolerance >= 0, "negative tolerance");
    unsigned k = slot(id);
    auto p = s_->file.data + s_->regions[k].local;
    auto n = channels()[k].count;
    auto lower = [&](ns target) {
        u64 lo = 0, hi = n;
        while (lo < hi) {
            auto m = lo + (hi - lo) / 2;
            if (timeAt(p + 24 * m) < target)
                lo = m + 1;
            else
                hi = m;
        }
        return lo;
    };
    if (!n)
        return std::nullopt;
    auto i = lower(t);
    // Subtract as unsigned: the distance between signed endpoints can be UINT64_MAX.
    if (i && (i == n || u64(t) - timeAt(p + 24 * (i - 1)) <= u64(timeAt(p + 24 * i)) - t))
        i = lower(timeAt(p + 24 * (i - 1)));
    auto entry = p + 24 * i;
    auto r = load(k, le(entry + 16));
    check(u32(entry + 8) == k, "nearest index");
    s_->checkTime(entry, r);
    if ((t >= r.t ? u64(t) - r.t : u64(r.t) - t) > u64(tolerance))
        return std::nullopt;
    return r;
}
} // namespace slambin
