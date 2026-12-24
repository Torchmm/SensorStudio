#pragma once
#include "slambin/reader.hpp"
#include <cstring>
#include <stdexcept>
#include <vector>
namespace slambin {
using Buf = std::vector<Byte>;
namespace disk {
inline constexpr unsigned v11 = 0x00010001, v12 = 0x00020001;
inline constexpr char chunkMagic[8] = "SBCHUNK";
inline constexpr u64 chunkHeader = 48, chunkEntry = 56;
static_assert(chunkHeader + chunkEntry == ChunkLimits::tableBytes(1));
} // namespace disk
template <class T> inline void check(bool v, const T &what) {
    if (!v)
        throw std::runtime_error(std::string("SlamBin: ") + what);
}
inline constexpr u64 max_frame = 512ull << 20;
inline u64 product(u64 a, u64 b, u64 limit = max_frame) {
    check(!b || a <= limit / b, "invalid or oversized region");
    return a * b;
}
inline unsigned number(const Json &a, const char *name) {
    const auto &x = a.at(name);
    check(x.is_number_unsigned() && x.get<u64>() <= UINT32_MAX, name);
    return x.get<unsigned>();
}
inline Bytes owned(Buf b) {
    auto v = std::make_shared<Buf>(std::move(b));
    return {std::shared_ptr<const Byte>(v, v->data()), v->size()};
}
} // namespace slambin
