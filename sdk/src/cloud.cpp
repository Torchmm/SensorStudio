#include "internal.hpp"
#include <zstd.h>
namespace slambin {
const Byte *Cloud::point(u64 i) const {
    check(i < u64(width) * height, "point outside frame");
    return points.data() + i / width * row_step + i % width * point_step;
}
Cloud Record::cloud() const { return decodeCloud(stored()); }
Cloud Record::decodeCloud(const Bytes &storedBytes) const {
    countDecode();
    const auto k = channel().kind;
    check(k == Kind::PointCloud2 || k == Kind::Livox, "not a point cloud");
    auto a = layout();
    bool livox = k == Kind::Livox;
    auto w = number(a, livox ? "point_num" : "width");
    auto h = livox ? 1u : number(a, "height");
    auto stride = livox ? 19u : number(a, "point_step");
    auto active = product(w, stride);
    unsigned line = livox ? unsigned(active) : number(a, "row_step");
    auto n = product(line, h);
    check(stride && active <= line && (h == 0 || line || w == 0), "cloud layout");
    bool be = !livox && a.at("big_endian").get<bool>();
    if (!livox) {
        const auto &fields = a.at("fields");
        check(fields.is_array() && fields.size() <= 4096, "fields");
        constexpr unsigned sizes[] = {0, 1, 1, 2, 2, 4, 4, 4, 8};
        for (const auto &f : fields) {
            check(f.size() == 4 && f.at(0).is_string() && f.at(1).is_number_unsigned() &&
                      f.at(2).is_number_unsigned() && f.at(3).is_number_unsigned(),
                  "point field");
            auto off = f.at(1).get<u64>(), type = f.at(2).get<u64>(), cnt = f.at(3).get<u64>();
            check(type > 0 && type < 9 && cnt && off <= stride &&
                      cnt <= (stride - off) / sizes[type],
                  "point field span");
        }
    }
    if (!(flags_ & 96)) {
        check(storedBytes.size == n, "raw cloud length");
        return {w, h, stride, line, be, std::move(a), storedBytes};
    }
    auto b = storedBytes.data();
    auto len = storedBytes.size;
    check(n && ZSTD_getFrameContentSize(b, len) == n && ZSTD_findFrameCompressedSize(b, len) == len,
          "invalid Zstd frame");
    Buf tmp(n), out(n);
    auto size = ZSTD_decompress(tmp.data(), n, b, len);
    check(!ZSTD_isError(size) && size == n, "Zstd decode");
    for (unsigned y = 0; y < h; ++y) {
        auto base = u64(y) * line;
        // Each byte plane is contiguous. Leave trailing row padding unchanged.
        for (unsigned j = 0; j < stride && w; ++j)
            for (unsigned i = 0; i < w; ++i)
                out[base + u64(i) * stride + j] = tmp[base + u64(j) * w + i];
        std::memcpy(out.data() + base + active, tmp.data() + base + active, line - active);
    }
    return {w, h, stride, line, be, std::move(a), owned(std::move(out))};
}
} // namespace slambin
