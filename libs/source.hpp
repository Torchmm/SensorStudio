#pragma once
#include "core.hpp"
#include <map>
#include <fstream>
#include <set>

namespace studio {
using Buffer = vector<Byte>;
struct Locator {
    ns record;
    u64 offset;
    unsigned volume;
    unsigned payloadBytes = UINT32_MAX;
    ns rosHeader = INT64_MIN;
};
struct Topic {
    string name, type, original, encoding, fingerprint, key, reason;
    Kind kind{};
    vector<Locator> rows;
    Json sources = Json::array();
    string definition, digest;
    vector<ns> selectedTimes;
    string groupTopic;
    unsigned camera = 0;
    std::shared_ptr<struct OrbviSource> orbvi;
};
struct Source {
    Path path;
    std::ifstream input;
    vector<Topic> topics;
    vector<Path> files;
    vector<string> warnings;
    struct Chunk {
        u64 offset;
        unsigned stored, raw;
        string codec;
    };
    vector<Chunk> chunks;
    unsigned cached = UINT32_MAX;
    Buffer cache;
    // Optional, caller-owned. The normal single-chunk path stays allocation-free on hits.
    using ChunkWindow = vector<std::pair<unsigned, Buffer>>;
    ChunkWindow *playbackWindow = nullptr;
    u64 chunkLoads = 0;
    bool compressed = false;
    bool prefetchHeaders = false;
    std::shared_ptr<void> session;
    unsigned active = UINT32_MAX;
    std::unique_ptr<Reader> sbin;
    Cancel cancel;
    Json options;
    std::function<void(const Json &, u64, u64)> bagProgress;
    explicit Source(Path, Cancel = {}, Json options = Json::object(),
                    std::function<bool(Source &)> restoreBag = {});
    void loose();
    unsigned add(string, string, string, string, string, string);
    void bag();
    void sqlite();
    const Buffer &chunk(unsigned);
    Buffer read(const Topic &, u64, size_t prefix = SIZE_MAX, size_t *messageSize = nullptr);
    unsigned payloadSize(const Topic &, u64);
    Json catalog() const;
    const Topic &find(const string &, const string &type = "", const string &key = "") const;
};
// Immutable snapshot belonging to one source and its validated mapping.
struct AnalysisIndex {
    Json channels;
    std::map<string, vector<ns>> stamps;
    ns origin = 0;
};
struct Frame {
    std::optional<ns> header;
    std::optional<u64> base;
    ns time = 0;
    bool timed = true;
    Json layout = Json::object();
    Buffer data;
};
void expandOrbvi(Source &);
unsigned orbviPayloadSize(Source &, const Topic &, u64);
unsigned filePayloadSize(const Source &, const Topic &, u64);
Frame readOrbvi(Source &, const Topic &, u64);
Frame readFileFrame(Source &, const Topic &, u64);
Json extract(Source &, const Topic &, const Path &, string format, bool lossy = false);
ns rosTime(Source &, const Topic &, u64, bool timebase, unsigned *payloadBytes = nullptr);
Frame decode(Source &, const Topic &, u64, const Json &);
Json preview(Source &, const Topic &, u64);
Json yaml(const Path &);
Json validate(Source &, const Json &);
Json suggestion(Source &);
using Progress = std::function<void(const string &, u64, u64)>;
enum class LivoxBasis { Original, Header };
using LivoxBases = std::map<string, LivoxBasis>;
Json convert(Source &, Json, Path, const Json &, const Json &, Progress = {},
             const std::set<string> &frdToFlu = {}, const AnalysisIndex *index = nullptr,
             const LivoxBases &livox = {});
Json profile(const string &, int distance = 0, bool allow = false, int level = 3);
ChunkLimits chunkLimits(const Json &);
Json clip(const Reader &, const Path &, const vector<string> &, const Json &, Cancel = {},
          Progress = {}, ChunkLimits = {}, const std::set<string> &frdToFlu = {},
          const LivoxBases &livox = {});
using PreviewSink =
    std::function<void(int, const Byte *, size_t, const Byte *, size_t, const Byte *, size_t)>;
Json compare(const Frame &, const vector<int> &, Cancel = {}, const PreviewSink & = {});
Json verify(const Path &, bool);
Json batchJob(const Path &, bool, Cancel = {});
Json mergeJob(const Path &, Cancel = {});
Json nativeStream(Source &, const Json &, const vector<string> &, const Json &, std::ostream &);
ns integer(const Json &);
} // namespace studio
