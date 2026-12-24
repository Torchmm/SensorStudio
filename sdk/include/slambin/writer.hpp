#pragma once
#include "reader.hpp"
namespace slambin {
struct Stamp {
    u64 ordinal;
    ns t;
    std::optional<ns> header, record;
    std::optional<u64> timebase;
};
// One producer. Input bytes may be reused as soon as append returns.
// No target is published until finish verifies the sealed file.
class Writer {
    struct Impl;
    std::unique_ptr<Impl> state;
    u64 sealedChunks = 0;

  public:
    // reserveBytes is the minimum free space to leave on the output volume.
    explicit Writer(const std::filesystem::path &, std::function<bool()> cancelled = {},
                    u64 reserveBytes = 0, ChunkLimits limits = {});
    ~Writer();
    unsigned add(std::string id, Kind, Json metadata);
    void append(unsigned slot, Stamp, const Byte *, size_t, const Json &layout,
                bool shuffled = false);
    void appendStored(unsigned slot, const Record &);
    // An empty fallback commits the staged JXL frames. A non-empty reason
    // discards this channel's trial and reopens the same slot for original images.
    void resolveImageTrial(unsigned slot, const std::string &fallback, int distance);
    u64 finish();
    u64 chunkCount() const { return sealedChunks; }
    void cancel() noexcept;
};
} // namespace slambin
