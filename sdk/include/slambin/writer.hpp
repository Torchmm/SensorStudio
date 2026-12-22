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

  public:
    // reserveBytes is the minimum free space to leave on the output volume.
    explicit Writer(const std::filesystem::path &, std::function<bool()> cancelled = {},
                    u64 reserveBytes = 0);
    ~Writer();
    unsigned add(std::string id, Kind, Json metadata);
    void append(unsigned slot, Stamp, const Byte *, size_t, const Json &layout,
                bool shuffled = false);
    void appendStored(unsigned slot, const Record &);
    u64 finish();
    void cancel() noexcept;
};
} // namespace slambin
