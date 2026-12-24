#pragma once
#include "source.hpp"
#include <cmath>
#include <cstring>
namespace studio::detail {
unsigned payloadLength(const string &type, bool cdr, const Byte *p, size_t available, size_t total);
struct Wire {
    const Buffer &b;
    bool cdr, big = false;
    size_t pos = 0;
    explicit Wire(const Buffer &data, bool ros2) : b(data), cdr(ros2) {
        if (cdr) {
            require(b.size() >= 4 && !b[0] && b[1] <= 1, "unsupported CDR header");
            big = !b[1];
            pos = 4;
        }
    }
    const Byte *take(size_t n) {
        require(pos <= b.size() && n <= b.size() - pos, "truncated message");
        pos += n;
        return b.data() + pos - n;
    }
    u64 get(unsigned n = 4) {
        if (cdr)
            pos += (n - (pos - 4) % n) % n;
        auto p = take(n);
        u64 v = 0;
        for (unsigned i = 0; i < n; i++)
            v |= u64(p[big ? n - 1 - i : i]) << (8 * i);
        return v;
    }
    ns headerStamp() {
        auto secs = get(), sub = get();
        require(sub < 1000000000, "invalid Header.stamp");
        return (cdr ? ns(int32_t(secs)) : ns(secs)) * 1000000000 + ns(sub);
    }
    string text() {
        auto n = get();
        require(n <= 1 << 20 && (!cdr || n), "string length");
        auto p = take(n);
        require(!cdr || p[n - 1] == 0, "invalid CDR string");
        return string((const char *)p, n - cdr);
    }
    Buffer blob() {
        auto n = get();
        auto p = take(n);
        return Buffer(p, p + n);
    }
    Json doubles(unsigned n) {
        Json a = Json::array();
        while (n--) {
            auto v = get(8);
            double d;
            std::memcpy(&d, &v, 8);
            require(std::isfinite(d), "non-finite IMU attribute");
            a.push_back(d);
        }
        return a;
    }
};
} // namespace studio::detail
