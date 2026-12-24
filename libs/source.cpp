#include "source.hpp"
#include "wire.hpp"
#include <fstream>
#include <sstream>
#include <cstring>
#include <bzlib.h>
#include <lz4frame.h>
#include <sqlite3.h>
#include <zstd.h>
#include <zlib.h>

namespace studio {
namespace {
constexpr unsigned limit = 512u << 20;
Buffer bytes(std::istream &f, unsigned n) {
    require(n <= limit, "record exceeds 512 MiB");
    Buffer v(n);
    if (n)
        require(bool(f.read((char *)v.data(), n)), "truncated bag");
    return v;
}
unsigned word(const Byte *p) {
    return p[0] | unsigned(p[1]) << 8 | unsigned(p[2]) << 16 | unsigned(p[3]) << 24;
}
unsigned length(std::istream &f) {
    Byte b[4];
    require(bool(f.read((char *)b, 4)), "truncated length");
    return word(b);
}
struct Fields : std::map<string, string> {
    explicit Fields(const Buffer &b) {
        for (size_t i = 0; i < b.size();) {
            require(b.size() - i >= 4, "short bag field");
            unsigned n = word(&b[i]);
            i += 4;
            require(n && n <= b.size() - i, "field length");
            string v((const char *)&b[i], n);
            i += n;
            auto j = v.find('=');
            require(j != string::npos && emplace(v.substr(0, j), v.substr(j + 1)).second,
                    "bag field");
        }
    }
    unsigned num(const string &key, size_t off = 0) const {
        auto &s = at(key);
        require(s.size() >= off + 4, "bag integer");
        return word((const Byte *)s.data() + off);
    }
    int op() const { return at("op").at(0); }
};
Fields header(std::istream &f, u64 &payload) {
    auto n = length(f);
    payload += u64(n) + 8; // header length, header bytes and payload length
    require(n <= 4u << 20, "bag header size");
    return Fields(bytes(f, n));
}
struct Block {
    const Buffer &data;
    size_t pos;
    unsigned size() {
        require(pos <= data.size() && data.size() - pos >= 4, "chunk offset");
        unsigned n = word(data.data() + pos);
        pos += 4;
        require(n <= data.size() - pos, "truncated chunk record");
        return n;
    }
    Buffer take() {
        unsigned n = size();
        pos += n;
        return Buffer(data.begin() + pos - n, data.begin() + pos);
    }
};
ns stamp(unsigned s, unsigned n) {
    require(n < 1000000000, "invalid record nanoseconds");
    return ns(s) * 1000000000 + n;
}
// Standard ROS1 messages have a fixed record header. Validate every key,
// width and opcode in-place. Other field orders still use the general parser.
struct MessageHeader {
    unsigned connection;
    ns record;
};
MessageHeader messageHeader(Block &b) {
    auto n = b.size();
    auto p = b.data.data() + b.pos;
    b.pos += n;
    if (n == 38 && word(p) == 4 && !std::memcmp(p + 4, "op=\x02", 4) &&
        word(p + 8) == 9 && !std::memcmp(p + 12, "conn=", 5) &&
        word(p + 21) == 13 && !std::memcmp(p + 25, "time=", 5))
        return {word(p + 17), stamp(word(p + 30), word(p + 34))};
    Fields h(Buffer(p, p + n));
    require(h.op() == 2, "invalid chunk locator");
    return {h.num("conn"), stamp(h.num("time"), h.num("time", 4))};
}
string fingerprint(const string &def) {
    return to_string(crc32(0, (const Byte *)def.data(), unsigned(def.size())));
}
struct Db {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> handle{nullptr, sqlite3_close};
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> rowid{nullptr, sqlite3_finalize};
    bool checked = false;
    // Read only a ROS header from an ordinary SQLite table. id need not alias rowid.
    bool prefix(u64 id, size_t bytes, Buffer &out, size_t *messageSize) {
        auto db = handle.get();
        if (!checked) {
            checked = true;
            bool shadow = false;
            query("pragma table_xinfo(messages)", [&](auto q) {
                auto name = reinterpret_cast<const char *>(sqlite3_column_text(q, 1));
                if (name && !sqlite3_stricmp(name, "_rowid_"))
                    shadow = true;
            });
            sqlite3_stmt *stmt = nullptr;
            if (!shadow && sqlite3_prepare_v2(db, "select _rowid_ from messages where id=?1", -1,
                                              &stmt, nullptr) == SQLITE_OK)
                rowid.reset(stmt);
        }
        if (!rowid)
            return false;
        auto q = rowid.get();
        sqlite3_reset(q);
        require(sqlite3_bind_int64(q, 1, sqlite3_int64(id)) == SQLITE_OK, "bind message id");
        int status = sqlite3_step(q);
        auto key = status == SQLITE_ROW && sqlite3_column_type(q, 0) == SQLITE_INTEGER
                       ? std::optional<sqlite3_int64>(sqlite3_column_int64(q, 0))
                       : std::nullopt;
        sqlite3_blob *raw = nullptr;
        if (key)
            sqlite3_blob_open(db, "main", "messages", "data", *key, 0, &raw);
        std::unique_ptr<sqlite3_blob, decltype(&sqlite3_blob_close)> blob(raw, sqlite3_blob_close);
        sqlite3_reset(q);
        if (!blob)
            return false;
        int size = sqlite3_blob_bytes(raw);
        require(size > 0, "empty message");
        if (messageSize)
            *messageSize = size_t(size);
        out.resize(std::min(bytes, size_t(size)));
        require(sqlite3_blob_read(raw, out.data(), int(out.size()), 0) == SQLITE_OK,
                "read message prefix");
        return true;
    }
    explicit Db(const Path &p) {
        sqlite3 *h = nullptr;
        auto rc = sqlite3_open_v2(p.u8string().c_str(), &h, SQLITE_OPEN_READONLY, nullptr);
        handle.reset(h);
        require(rc == SQLITE_OK, "open SQLite");
        sqlite3_limit(h, SQLITE_LIMIT_LENGTH, limit);
    }
    template <class F> void query(string sql, F fn) {
        sqlite3_stmt *q = nullptr;
        auto db = handle.get();
        int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &q, nullptr);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(q, sqlite3_finalize);
        require(rc == SQLITE_OK, sqlite3_errmsg(db));
        while ((rc = sqlite3_step(q)) == SQLITE_ROW)
            fn(q);
        require(rc == SQLITE_DONE, sqlite3_errmsg(db));
    }
};
string col(sqlite3_stmt *q, int i) {
    auto v = sqlite3_column_text(q, i);
    return v ? (const char *)v : "";
}
} // namespace
Source::Source(Path p, Cancel stop, Json opt, std::function<bool(Source &)> restoreBag)
    : path(fs::canonical(p)), cancel(stop), options(std::move(opt)) {
    if (fs::is_directory(path)) {
        if (fs::exists(path / "metadata.yaml"))
            path /= "metadata.yaml";
        else {
            vector<Path> dbs;
            for (auto &e : fs::directory_iterator(path))
                if (e.is_regular_file() && e.path().extension() == ".db3")
                    dbs.push_back(e.path());
            if (dbs.empty()) {
                loose();
                return;
            }
            valid(dbs.size() == 1, "需要 metadata.yaml 确认分卷顺序");
            path = dbs.front();
        }
    }
    if (path.filename() == "metadata.yaml")
        sqlite();
    else {
        std::ifstream f(path, std::ios::binary);
        char sig[16] = {};
        f.read(sig, 16);
        if (!memcmp(sig, "#ROSBAG V2.0\n", 13)) {
            if (!restoreBag || !restoreBag(*this))
                bag();
        } else if (!memcmp(sig, "SQLite format 3", 16))
            sqlite();
        else if (!memcmp(sig, "SLAMBIN", 8)) {
            sbin = std::make_unique<Reader>(path);
            for (auto &c : sbin->channels()) {
                Topic t{c.id,
                        c.meta.at("source_type"),
                        c.meta.at("source_type"),
                        "sbin",
                        "",
                        c.id,
                        c.count ? "" : "空通道",
                        c.kind == Kind::Jxl ? Kind::Image : c.kind};
                t.sources.push_back(c.meta.at("source_topic"));
                t.rows.reserve(c.count);
                t.selectedTimes.reserve(c.count);
                for (u64 i = 0; i < c.count; i++) {
                    checkpoint(cancel);
                    auto r = sbin->at(c.id, i);
                    t.rows.push_back({r.record_ns.value_or(r.t), r.ordinal, 0});
                    t.selectedTimes.push_back(r.t);
                }
                topics.push_back(std::move(t));
            }
            return;
        } else
            loose();
    }
    for (auto &t : topics)
        if (t.rows.empty())
            t.reason = "空通道";
}
unsigned Source::add(string name, string raw, string enc, string hash, string def, string src) {
    auto type = raw;
    if (std::count(type.begin(), type.end(), '/') == 1)
        type.insert(type.find('/') + 1, "msg/");
    string fp = hash + "-" + fingerprint(def);
    string key = name + "|" + type + "|" + enc + "|" + fp;
    for (unsigned i = 0; i < topics.size(); i++)
        if (topics[i].key == key) {
            topics[i].sources.push_back(src);
            return i;
        }
    Topic t{name, type, raw, enc, fp, key};
    t.definition = def;
    t.digest = hash;
    t.sources.push_back(src);
    if (type == "sensor_msgs/msg/Imu")
        t.kind = Kind::Imu;
    else if (type == "sensor_msgs/msg/Image" || type == "sensor_msgs/msg/CompressedImage")
        t.kind = Kind::Image;
    else if (type == "sensor_msgs/msg/PointCloud2")
        t.kind = Kind::PointCloud2;
    else if (type == "livox_ros_driver/msg/CustomMsg" ||
             type == "livox_ros_driver2/msg/CustomMsg") {
        t.kind = Kind::Livox;
        std::istringstream lines(def);
        string line, section = "root";
        vector<string> fields;
        while (std::getline(lines, line)) {
            std::istringstream words(line.substr(0, line.find('#')));
            string key, member;
            if (!(words >> key >> member))
                continue;
            if (key == "MSG:") {
                section = member;
                continue;
            }
            if (section != "root" && section.find("/CustomPoint") == string::npos)
                continue;
            fields.push_back(key.substr(key.rfind('/') + 1) + " " + member);
        }
        if (fields != vector<string>{"Header header", "uint64 timebase", "uint32 point_num",
                                     "uint8 lidar_id", "uint8[3] rsvd", "CustomPoint[] points",
                                     "uint32 offset_time", "float32 x", "float32 y", "float32 z",
                                     "uint8 reflectivity", "uint8 tag", "uint8 line"})
            t.reason = "Livox 消息定义缺失或不兼容";
    } else
        t.reason = def.empty() ? "缺少定义或无适配器" : "不支持该消息类型";
    if (enc == "ros1" && t.kind != Kind::Livox && t.reason.empty()) {
        static const std::map<string, string> expected = {
            {"sensor_msgs/msg/Imu", "6a62c6daae103f4ff57a132d6f95cec2"},
            {"sensor_msgs/msg/Image", "060021388200f6f0f447d0fcd9c64743"},
            {"sensor_msgs/msg/CompressedImage", "8f7a12909da2c9d3332d540a0977563f"},
            {"sensor_msgs/msg/PointCloud2", "1158d486dd51d683ce2f1be655c3c181"}};
        if (expected.at(type) != hash)
            t.reason = "ROS 1 类型指纹不兼容";
    }
    if (enc != "cdr" && enc != "ros1")
        t.reason = "不支持的序列化格式";
    topics.push_back(std::move(t));
    return unsigned(topics.size() - 1);
}
const Buffer &Source::chunk(unsigned i) {
    if (i == cached)
        return cache;
    auto &c = chunks.at(i);
    if (playbackWindow) {
        // Keep a small working set for interleaved traces and video. Capacity (not
        // just size) is charged so an oversized chunk cannot pin the entire budget.
        auto &recent = *playbackWindow;
        constexpr size_t limitBytes = 12u << 20;
        Buffer hit;
        size_t occupied = 0;
        for (auto it = recent.begin(); it != recent.end();) {
            if (it->first == i) {
                hit = std::move(it->second);
                it = recent.erase(it);
            } else {
                occupied += it->second.capacity();
                ++it;
            }
        }
        if (cached != UINT32_MAX && cache.capacity() <= limitBytes) {
            while (recent.size() >= 8 || occupied + cache.capacity() > limitBytes) {
                occupied -= recent.front().second.capacity();
                recent.erase(recent.begin());
            }
            recent.emplace_back(cached, std::move(cache));
            cached = UINT32_MAX;
        }
        if (!hit.empty()) {
            cache = std::move(hit);
            cached = i;
            return cache;
        }
    }
    ++chunkLoads;
    if (!input.is_open())
        input.open(path, std::ios::binary);
    auto &f = input;
    f.seekg(c.offset);
    require(c.raw <= limit, "chunk limit");
    cached = UINT32_MAX;
    cache.resize(c.raw);
    if (c.codec == "none") {
        require(c.stored == c.raw, "chunk length");
        require(bool(f.read(reinterpret_cast<char *>(cache.data()), c.raw)), "truncated raw chunk");
        cached = i;
        return cache;
    }
    auto b = bytes(f, c.stored);
    if (c.codec == "bz2") {
        auto n = c.raw;
        require(BZ2_bzBuffToBuffDecompress((char *)cache.data(), &n, (char *)b.data(), c.stored, 0,
                                           0) == BZ_OK &&
                    n == c.raw,
                "BZ2 decode");
    } else if (c.codec == "lz4") {
        LZ4F_dctx *ctx = nullptr;
        require(!LZ4F_isError(LZ4F_createDecompressionContext(&ctx, LZ4F_VERSION)), "LZ4 init");
        std::unique_ptr<LZ4F_dctx, decltype(&LZ4F_freeDecompressionContext)> guard(
            ctx, LZ4F_freeDecompressionContext);
        size_t in = 0, out = 0, more;
        do {
            size_t a = b.size() - in, z = cache.size() - out;
            more = LZ4F_decompress(ctx, cache.data() + out, &z, b.data() + in, &a, nullptr);
            require(!LZ4F_isError(more) && (a || z), "LZ4 decode");
            in += a;
            out += z;
        } while (more);
        require(in == b.size() && out == c.raw, "LZ4 length");
    } else
        throw Error(3, "inspect", "unsupported chunk " + c.codec);
    cached = i;
    return cache;
}
// Read only the variable-length message header. These are the actual array
// lengths, not estimates based on a typical frame. A long header or unrecognized
// layout falls back to the ordinary decoder. Export still checks every field.
unsigned detail::payloadLength(const string &type, bool cdr, const Byte *p,
                               size_t available, size_t total) {
    if (!p || available < 12)
        return UINT32_MAX;
    try {
        Buffer prefix(p, p + std::min<size_t>(available, 512));
        detail::Wire w(prefix, cdr);
        if (!cdr)
            w.get();
        w.headerStamp();
        w.text();
        u64 bytes = 0, tail = 0;
        if (type == "sensor_msgs/msg/CompressedImage") {
            w.text();
            bytes = w.get();
        } else if (type == "sensor_msgs/msg/Image") {
            auto height = w.get();
            w.get();
            w.text();
            w.get(1);
            auto stride = w.get();
            bytes = w.get();
            if (bytes != stride * height)
                return UINT32_MAX;
        } else if (type == "sensor_msgs/msg/PointCloud2") {
            auto height = w.get();
            w.get();
            auto fields = w.get();
            if (fields > 4096)
                return UINT32_MAX;
            for (u64 i = 0; i < fields; ++i) {
                w.text();
                w.get();
                w.get(1);
                w.get();
            }
            w.get(1);
            w.get();
            auto stride = w.get();
            bytes = w.get();
            tail = 1; // is_dense
            if (bytes != height * stride)
                return UINT32_MAX;
        } else if (type == "livox_ros_driver/msg/CustomMsg" ||
                   type == "livox_ros_driver2/msg/CustomMsg") {
            w.get(8);
            auto count = w.get();
            w.take(4);
            if (count != w.get())
                return UINT32_MAX;
            bytes = count * 19;
            // CDR aligns each following point's uint32 offset_time.
            if (cdr && count)
                tail = count - 1;
        } else {
            return UINT32_MAX;
        }
        auto end = w.pos + bytes + tail;
        if (end <= total && total - end <= (cdr ? 3u : 0u) && bytes <= limit)
            return unsigned(bytes);
    } catch (const Error &) {
        // An incomplete prefix cannot be used to determine the stored size.
    }
    return UINT32_MAX;
}
// Read the small ROS 1 connection directory before walking per-chunk indices.
// Actual locators and counts are still independently checked in bag().
static Json bagSummary(const Path &path, u64 offset, u64 end, unsigned expected, Cancel cancel,
                       std::map<unsigned, string> &types) {
    if (!offset || offset >= end || end - offset > 32ull * 1024 * 1024)
        return {};
    std::ifstream input(path, std::ios::binary);
    input.seekg(offset);
    std::map<unsigned, Json> entries;
    std::map<unsigned, u64> counts;
    unsigned seen = 0;
    while (offset < end) {
        checkpoint(cancel);
        auto h = header(input, offset);
        auto n = length(input);
        if (offset > end || n > end - offset || n > 4u << 20)
            return {};
        offset += n;
        auto bytesRead = bytes(input, n);
        if (h.op() == 7) {
            Fields d(bytesRead);
            auto type = d.at("type");
            if (std::count(type.begin(), type.end(), '/') == 1)
                type.insert(type.find('/') + 1, "msg/");
            types[h.num("conn")] = type;
            entries[h.num("conn")] = {{"topic", h.at("topic")}, {"type", d.at("type")}};
        } else if (h.op() == 6) {
            if (n != 8ull * h.num("count"))
                return {};
            ++seen;
            for (unsigned k = 0; k < n; k += 8)
                counts[word(&bytesRead[k])] += word(&bytesRead[k + 4]);
        } else
            return {};
    }
    if (seen != expected)
        return {};
    Json results = Json::array();
    for (auto &entry : entries) {
        entry.second["count"] = counts[entry.first];
        results.push_back(std::move(entry.second));
    }
    return results;
}
// Confirm the record locator before retaining its 12-byte ROS Header prefix.
// Unsupported or malformed messages fall back to the regular checked decoder.
static ns prefetchedStamp(const Buffer &data, Locator &loc, unsigned connection, const string &type) {
    if (data.empty())
        return INT64_MIN;
    try {
        Block b{data, size_t(loc.offset)};
        auto h = messageHeader(b);
        if (h.connection != connection || h.record != loc.record)
            return INT64_MIN;
        auto n = b.size();
        if (n < 12)
            return INT64_MIN;
        if (type != "sensor_msgs/msg/Imu")
            loc.payloadBytes = detail::payloadLength(type, false, data.data() + b.pos, n, n);
        return stamp(word(&data[b.pos + 4]), word(&data[b.pos + 8]));
    } catch (const std::exception &) {
        return INT64_MIN;
    }
}
void Source::bag() {
    Buffer raw;
    std::map<unsigned, string> types;
    bool sequential = false;
    // Track the cursor explicitly. tellg on some filebuf implementations
    // synchronizes the underlying file for every section of a sequential scan.
    const auto end = fs::file_size(path);
    vector<char> readAhead((bagProgress || prefetchHeaders) && end <= (2ull << 30)
                               ? 1u << 20 : 8192u);
    std::ifstream f;
#ifndef _WIN32
    f.rdbuf()->pubsetbuf(readAhead.data(), readAhead.size());
#endif
    f.open(path, std::ios::binary);
#ifdef _WIN32
    f.rdbuf()->pubsetbuf(readAhead.data(), readAhead.size());
#endif
    u64 cursor = 13;
    f.seekg(cursor);
    std::map<unsigned, unsigned> ids;
    std::map<unsigned, vector<Locator>> index;
    auto connection = [&](const Fields &h, const Fields &d) {
        auto id = h.num("conn");
        if (!ids.count(id))
            ids[id] = add(h.at("topic"), d.at("type"), "ros1", d.at("md5sum"),
                          d.count("message_definition") ? d.at("message_definition") : "",
                          "conn:" + to_string(id));
    };
    bool indexed = true;
    u64 expectedRows = 0;
    unsigned seenChunks = 0, expectedChunks = 0;
    std::map<unsigned, u64> reported;
    while (cursor < end) {
        checkpoint(cancel);
        auto h = header(f, cursor);
        auto n = length(f);
        u64 start = cursor;
        require(start <= end && n <= end - start, "truncated bag section");
        cursor += n;
        bool consumed = false;
        switch (h.op()) {
        case 3:
            indexed = h.num("index_pos") || h.num("index_pos", 4);
            expectedChunks = h.num("chunk_count");
            if (indexed && (bagProgress || prefetchHeaders)) {
                Json summary;
                try {
                    u64 offset = h.num("index_pos") + (u64(h.num("index_pos", 4)) << 32);
                    summary = bagSummary(path, offset, end, expectedChunks, cancel, types);
                } catch (const std::exception &) {
                    checkpoint(cancel);
                }
                if (!summary.empty()) {
                    if (bagProgress)
                        bagProgress(summary, 0, expectedChunks);
                    // Bound automatic read-ahead. Large sources retain sparse discovery.
                    sequential = end <= (2ull << 30);
                }
            }
            break;
        case 6:
            if (indexed) {
                ++seenChunks;
                require(n == 8ull * h.num("count"), "chunk summary length");
                auto b = bytes(f, n);
                for (unsigned k = 0; k < n; k += 8) {
                    auto count = word(&b[k + 4]);
                    reported[word(&b[k])] += count;
                    expectedRows += count;
                }
            }
            break;
        case 7:
            connection(h, Fields(bytes(f, n)));
            break;
        case 5:
            chunks.push_back({start, n, h.num("size"), h.at("compression")});
            raw.clear();
            if (sequential && chunks.back().codec == "none" && n == chunks.back().raw &&
                n <= 16u << 20) {
                raw.resize(n);
                if (n)
                    require(bool(f.read(reinterpret_cast<char *>(raw.data()), n)), "raw chunk");
                consumed = true;
            }
            if (bagProgress && chunks.size() % 16 == 0)
                bagProgress(nullptr, chunks.size(), expectedChunks);
            break;
        case 4:
            if (indexed) {
                require(!chunks.empty() && n == 12ull * h.num("count"), "chunk index");
                auto b = bytes(f, n);
                auto conn = h.num("conn");
                auto &rows = index[conn];
                const auto &type = types[conn];
                for (unsigned j = 0; j < n; j += 12) {
                    Locator loc{stamp(word(&b[j]), word(&b[j + 4])), word(&b[j + 8]),
                                unsigned(chunks.size() - 1)};
                    loc.rosHeader = prefetchedStamp(raw, loc, conn, type);
                    rows.push_back(loc);
                }
            }
            break;
        }
        // Index, connection and summary records are already consumed. Avoid discarding
        // the stream read-ahead buffer between consecutive index blocks.
        if (!consumed && !(h.op() == 7 || (indexed && (h.op() == 4 || h.op() == 6))))
            f.seekg(start + n);
    }
    if (indexed && expectedChunks) {
        require(chunks.size() == expectedChunks && seenChunks == expectedChunks,
                "missing bag chunk or summary");
        u64 actual = 0;
        for (auto &it : index) {
            require(it.second.size() == reported[it.first], "incomplete chunk index");
            actual += it.second.size();
        }
        require(actual == expectedRows, "bag message count mismatch");
    }
    if (!indexed || (index.empty() && !chunks.empty())) {
        warnings.push_back("无索引，已按块只读重建");
        for (unsigned i = 0; i < chunks.size(); i++) {
            checkpoint(cancel);
            Block b{chunk(i), 0};
            while (b.pos < b.data.size()) {
                auto off = b.pos;
                Fields h(b.take());
                if (h.op() == 7)
                    connection(h, Fields(b.take()));
                else {
                    if (h.op() == 2)
                        index[h.num("conn")].push_back(
                            {stamp(h.num("time"), h.num("time", 4)), off, i});
                    auto len = b.size();
                    b.pos += len;
                }
            }
        }
    }
    for (auto &[id, v] : index) {
        auto &rows = topics.at(ids.at(id)).rows;
        rows.insert(rows.end(), v.begin(), v.end());
    }
    for (auto &t : topics)
        std::sort(t.rows.begin(), t.rows.end(), [](auto &a, auto &b) {
            return std::tie(a.volume, a.offset) < std::tie(b.volume, b.offset);
        });
}
void Source::sqlite() {
    if (path.filename() == "metadata.yaml") {
        auto info = yaml(path).at("rosbag2_bagfile_information");
        require(info.at("storage_identifier") == "sqlite3", "expected sqlite3 metadata");
        auto mode = info.contains("compression_mode") && !info["compression_mode"].is_null()
                        ? info.at("compression_mode").get<string>()
                        : "";
        compressed = mode == "MESSAGE" || mode == "message";
        if (!mode.empty() && (!compressed || info.value("compression_format", "") != "zstd"))
            throw Error(3, "inspect", "unsupported ROS 2 compression: " + mode);
        for (auto &item : info.at("relative_file_paths")) {
            auto rel = fs::u8path(item.get<string>());
            valid(!rel.has_root_path(), "absolute volume path");
            auto file = fs::canonical(path.parent_path() / rel);
            auto local = file.lexically_relative(path.parent_path());
            valid(!local.empty() && *local.begin() != ".." &&
                      std::find(files.begin(), files.end(), file) == files.end(),
                  "duplicate or external volume");
            files.push_back(file);
        }
    } else {
        files.push_back(path);
        warnings.push_back("单卷范围");
    }
    require(!files.empty(), "no volumes");
    std::optional<ns> previous;
    for (unsigned i = 0; i < files.size(); i++) {
        Db db(files[i]);
        std::map<ns, unsigned> ids;
        std::map<string, string> defs;
        bool hasHash = false;
        db.query("PRAGMA table_info(topics)", [&](auto q) {
            if (col(q, 1) == "type_description_hash")
                hasHash = true;
        });
        db.query("select 1 from sqlite_master where name='message_definitions'", [&](auto) {
            db.query("select topic_type,encoded_message_definition from message_definitions",
                     [&](auto q) { defs[col(q, 0)] = col(q, 1); });
        });
        db.query(string("select id,name,type,serialization_format,") +
                     (hasHash ? "type_description_hash" : "''") + " from topics order by id",
                 [&](auto q) {
                     auto id = sqlite3_column_int64(q, 0);
                     ids[id] = add(col(q, 1), col(q, 2), col(q, 3), col(q, 4), defs[col(q, 2)],
                                   files[i].filename().u8string() + "#" + to_string(id));
                 });
        ns low = INT64_MAX, high = INT64_MIN;
        db.query("select id,topic_id,timestamp from messages order by id", [&](auto q) {
            checkpoint(cancel);
            auto id = sqlite3_column_int64(q, 0);
            ns time = sqlite3_column_int64(q, 2);
            require(id >= 0 && sqlite3_column_type(q, 2) == SQLITE_INTEGER,
                    "missing record time or negative id");
            topics.at(ids.at(sqlite3_column_int64(q, 1))).rows.push_back({time, u64(id), i});
            low = std::min(low, time);
            high = std::max(high, time);
        });
        if (previous && low <= *previous)
            warnings.push_back("分卷记录时间重叠");
        if (low <= high)
            previous = high;
    }
    expandOrbvi(*this);
}
unsigned Source::payloadSize(const Topic &t, u64 row) {
    auto cachedSize = t.rows.at(row).payloadBytes;
    if (cachedSize != UINT32_MAX)
        return cachedSize;
    if (t.orbvi)
        return orbviPayloadSize(*this, t, row);
    if (t.encoding == "file")
        return filePayloadSize(*this, t, row);
    if (t.encoding == "ros1" || t.encoding == "cdr") {
        size_t size = 0;
        auto b = read(t, row, 512, &size);
        return detail::payloadLength(t.type, t.encoding == "cdr", b.data(), b.size(), size);
    }
    return UINT32_MAX;
}
Buffer Source::read(const Topic &t, u64 row, size_t prefix, size_t *messageSize) {
    checkpoint(cancel);
    auto loc = t.rows.at(row);
    if (t.encoding == "ros1") {
        Block b{chunk(loc.volume), size_t(loc.offset)};
        auto h = messageHeader(b);
        require(h.record == loc.record &&
                    std::find(t.sources.begin(), t.sources.end(),
                              "conn:" + to_string(h.connection)) != t.sources.end(),
                "invalid chunk locator");
        auto length = b.size();
        if (messageSize)
            *messageSize = length;
        auto size = std::min<size_t>(prefix, length);
        return Buffer(b.data.begin() + b.pos, b.data.begin() + b.pos + size);
    }
    if (!session || active != loc.volume) {
        session = std::make_shared<Db>(files.at(loc.volume));
        active = loc.volume;
    }
    auto &db = *std::static_pointer_cast<Db>(session);
    Buffer b;
    if (!compressed && prefix != SIZE_MAX && db.prefix(loc.offset, prefix, b, messageSize))
        return b;
    db.query("select data from messages where id=" + to_string(loc.offset), [&](auto q) {
        auto p = (const Byte *)sqlite3_column_blob(q, 0);
        int n = sqlite3_column_bytes(q, 0);
        require(n > 0 && p, "empty message");
        if (messageSize)
            *messageSize = size_t(n);
        b.assign(p, p + (compressed ? size_t(n) : std::min<size_t>(prefix, n)));
    });
    require(!b.empty(), "message disappeared");
    if (!compressed)
        return b;
    auto n = ZSTD_getFrameContentSize(b.data(), b.size());
    require(n <= limit, "Zstd message size");
    Buffer out(n);
    require(ZSTD_decompress(out.data(), n, b.data(), b.size()) == n, "Zstd message decode");
    if (messageSize)
        *messageSize = out.size();
    if (out.size() > prefix)
        out.resize(prefix);
    return out;
}
Json Source::catalog() const {
    Json rows = Json::array();
    for (auto &t : topics) {
        Json start = nullptr, end = nullptr;
        if (!t.rows.empty()) {
            auto mm = std::minmax_element(t.rows.begin(), t.rows.end(),
                                          [](auto &a, auto &b) { return a.record < b.record; });
            start = to_string(mm.first->record);
            end = to_string(mm.second->record);
        }
        rows.push_back({{"topic", t.name},
                        {"normalized_type", t.type},
                        {"original_type", t.original},
                        {"source_id", path.filename().u8string()},
                        {"sources", t.sources},
                        {"stream_key", t.key},
                        {"fingerprint", t.fingerprint},
                        {"encoding", t.encoding},
                        {"count", to_string(t.rows.size())},
                        {"first_record_ns", start},
                        {"last_record_ns", end},
                        {"precision", "exact"},
                        {"supported", t.reason.empty()},
                        {"reason", t.reason}});
        if (t.orbvi)
            rows.back().update(Json{{"source_topic", t.groupTopic}, {"camera_id", t.camera},
                                    {"source_groups", to_string(t.rows.size())}});
    }
    return {{"version", 1}, {"topics", rows}, {"warnings", warnings}};
}
const Topic &Source::find(const string &n, const string &type, const string &key) const {
    const Topic *result = nullptr;
    for (auto &t : topics)
        if (t.name == n && (type.empty() || type == t.type) && (key.empty() || t.key == key)) {
            valid(!result, "同名话题需指定 stream_key: " + n);
            result = &t;
        }
    valid(result, "话题缺失或结构不匹配: " + n);
    return *result;
}
} // namespace studio
