#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>
namespace slambin {
using u64 = std::uint64_t;
using ns = std::int64_t;
using Byte = std::uint8_t;
using Json = nlohmann::json;
enum class Kind : unsigned { Imu = 1, Image = 2, PointCloud2 = 3, Livox = 4, Jxl = 6 };
struct Channel {
    std::string id;
    Kind kind;
    u64 count;
    Json meta;
};
struct Bytes {
    // Keeps either the mapping or the decoded buffer alive, even after Reader is gone.
    std::shared_ptr<const Byte> owner;
    std::size_t size = 0;
    const Byte *data() const { return owner.get(); }
};
struct Imu {
    ns t;
    std::array<double, 3> accel, gyro;
};
struct Image {
    unsigned width, height, stride;
    std::string encoding;
    Bytes pixels;
};
#if SBIN_HAS_IMAGES
// Reconstruct the original JPEG bitstream without allocating decoded pixels.
Bytes restoreJPEG(Bytes, const Json &);
Image decodeImage(Bytes, const Json &, Bytes *restored = nullptr);
#endif
struct Cloud {
    unsigned width, height, point_step, row_step;
    bool big_endian;
    Json layout;
    Bytes points;
    // Addresses one point, skipping row padding. Never cast a packed point to a C++ struct.
    const Byte *point(u64 i) const;
};
struct State;
class Record {
    friend class Reader;
    friend class Writer;
    std::shared_ptr<const State> state_;
    unsigned slot_ = 0;
    u64 pos_ = 0, len_ = 0;
    unsigned crc_ = 0, flags_ = 0;
    Record() = default;
    void countDecode() const;
    Imu decodeImu(const Bytes &) const;
#if SBIN_HAS_IMAGES
    Image decodePixels(const Bytes &) const;
#endif
#if SBIN_HAS_CLOUD
    Cloud decodeCloud(const Bytes &) const;
#endif

  public:
    u64 row = 0, ordinal = 0;
    ns t = 0;
    std::optional<ns> header_ns, record_ns;
    std::optional<u64> timebase;
    const Channel &channel() const;
    Json layout() const;
    std::string codec() const;
    Bytes stored() const;
    u64 storedOffset() const { return pos_; }
    u64 storedSize() const { return len_; }
    Imu imu() const;
#if SBIN_HAS_IMAGES
    Image image() const;
    Bytes restoredJPEG() const;
#endif
#if SBIN_HAS_CLOUD
    Cloud cloud() const;
#endif
};
enum class Order { Time, Source };
struct Stats {
    u64 imu, images, clouds, storedBytes;
};
// Chunk boundaries are inclusive actual timestamps. A byte split can put the
// same timestamp in consecutive chunks. firstIndex is a global time-index row.
struct ChunkLimits {
    u64 spanNs = 1000000000;
    u64 bytes = 64ull << 20;
    // Called after the first row of a non-empty chunk, in nondecreasing time order.
    bool split(ns first, ns t, u64 used, u64 next) const {
        return u64(t) - u64(first) >= spanNs || used > bytes || next > bytes - used;
    }
    static constexpr u64 tableBytes(u64 chunks) { return 48 + chunks * 56; }
};
struct ChunkInfo {
    ns firstTime, lastTime;
    u64 firstIndex, count, offset, bytes;
    unsigned crc;
};
struct Capabilities {
    bool images, cloud;
};
class Cursor;
class Reader {
    friend class Cursor;
    friend class Writer;
    std::shared_ptr<const State> s_;
    unsigned slot(const std::string &) const;
    Record load(unsigned, u64) const;
    void verifyImpl(bool full, const std::function<bool()> &stop,
                    const std::function<void(u64, u64)> &progress) const;

  public:
    explicit Reader(const std::filesystem::path &);
    const std::vector<Channel> &channels() const;
    std::string format() const;
    // Legacy 1.1 has no chunks. lowerBoundChunk returns chunkCount() past EOF.
    std::optional<ChunkLimits> chunkLimits() const;
    u64 chunkCount() const;
    ChunkInfo chunk(u64 index) const;
    u64 lowerBoundChunk(ns t) const;
    // row is local to this file. ordinal is preserved across slicing.
    Record at(const std::string &id, u64 row) const;
    Record atOrdinal(const std::string &id, u64 ordinal) const;
    std::optional<Record> nearest(const std::string &, ns t, ns tolerance) const;
    // Time ordered [start,end). Empty IDs select all. Return false to stop.
    // Unselected payloads are never visited. Separate calls may run on different threads.
    void scan(const std::vector<std::string> &ids, const std::function<bool(const Record &)> &visit,
              ns start = std::numeric_limits<ns>::min(),
              std::optional<ns> end = std::nullopt) const;
    // Checks section CRCs, both index orders and all record bounds, not semantic decode.
    void verify() const;
    void verifyFull() const;
    // true requests semantic decoding as well. A true cancellation result throws.
    void verifyInterruptible(bool full, const std::function<bool()> &cancelled) const;
    static Capabilities capabilities();
    Stats stats() const;
    std::vector<Imu> readImuBlock(const std::string &, u64 first, u64 count) const;
    Cursor query(const std::vector<std::string> &ids, Order order = Order::Time,
                 ns start = INT64_MIN, std::optional<ns> end = {}) const;
};
class Cursor {
    friend class Reader;
    Reader db;
    std::vector<bool> enabled;
    unsigned slot = 0;
    bool local = false, source = false, cancelled = false;
    ns start;
    std::optional<ns> until;
    u64 pos = 0, first = 0, limit = 0;
    const Byte *index = nullptr;
    Cursor(Reader, const std::vector<std::string> &, Order, ns, std::optional<ns>);
    std::optional<Record> lookup(u64) const;

  public:
    void seek(ns);
    void seekOrdinal(u64);
    std::optional<Record> next();
    std::optional<Record> previous();
    bool end() const;
    void cancel() { cancelled = true; }
};
} // namespace slambin
