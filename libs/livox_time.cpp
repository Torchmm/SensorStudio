#include "livox_time.hpp"
#include <charconv>

namespace studio {
namespace {
constexpr auto basisKey = "livox_point_time_base";
constexpr auto originalKey = "livox_original_timebase_ns";
bool usable(std::optional<ns> header) {
    // ROS stamp seconds fit in 32 bits. Reserve room for any uint32 offset_time.
    return header && *header >= 0 && *header <= INT64_MAX - UINT32_MAX;
}
bool mismatch(u64 base, ns selected) {
    if (selected < 0)
        return selected < -ns(LivoxCheck::limit) || base > LivoxCheck::limit - u64(-selected);
    auto t = u64(selected);
    return (base >= t ? base - t : t - base) > LivoxCheck::limit;
}
} // namespace

void LivoxCheck::observe(u64 ordinal, ns selected, std::optional<ns> header, u64 original) {
    ++checked;
    if (mismatch(original, selected)) {
        ++originalMismatch;
        if (!firstOriginalMismatch)
            firstOriginalMismatch = ordinal;
    }
    if (!usable(header)) {
        ++invalidHeader;
        if (!first)
            first = ordinal;
        return;
    }
    auto h = u64(*header);
    if (mismatch(h, selected)) {
        ++headerMismatch;
        if (!firstHeaderMismatch)
            firstHeaderMismatch = ordinal;
    }
    auto diff = original < h ? h - original : original - h;
    if (diff > peak) {
        peak = diff;
        earlier = original < h;
    }
    if (diff > limit) {
        ++differing;
        if (!first)
            first = ordinal;
    }
}

Json LivoxCheck::report(LivoxBasis basis) const {
    auto scan = basis == LivoxBasis::Header ? firstHeaderMismatch : firstOriginalMismatch;
    return {{"basis", basis == LivoxBasis::Header ? "header" : "timebase"},
            {"checked", checked}, {"threshold_ns", to_string(limit)},
            {"timebase_header_mismatch", differing}, {"invalid_header", invalidHeader},
            {"first_anomaly_ordinal", first ? Json(to_string(*first)) : Json(nullptr)},
            {"first_scan_mismatch_ordinal", scan ? Json(to_string(*scan)) : Json(nullptr)},
            {"peak_timebase_minus_header_ns", checked == invalidHeader ? Json(nullptr)
                                                : Json((earlier ? "-" : "") + to_string(peak))},
            {"original_scan_mismatch", originalMismatch}, {"header_scan_mismatch", headerMismatch},
            {"effective_scan_mismatch", basis == LivoxBasis::Header ? headerMismatch : originalMismatch}};
}

LivoxBasis storedBasis(const Json &meta) {
    auto mode = meta.value(basisKey, "timebase");
    valid(mode == "timebase" || mode == "header", "未知 Livox 逐点时间基准");
    return mode == "header" ? LivoxBasis::Header : LivoxBasis::Original;
}

void markBasis(Json &meta, LivoxBasis basis) {
    if (basis == LivoxBasis::Header)
        meta[basisKey] = "header";
    else
        meta.erase(basisKey); // Unmarked archives use the original device timebase.
}

u64 originalBase(const Record &r, const Json &layout) {
    require(r.timebase.has_value(), "Livox 缺少 timebase");
    if (storedBasis(r.channel().meta) == LivoxBasis::Original)
        return *r.timebase;
    require(layout.contains(originalKey) && layout.at(originalKey).is_string(),
            "Livox 缺少原始 timebase，无法还原");
    const auto &text = layout.at(originalKey).get_ref<const string &>();
    u64 value = 0;
    auto end = text.data() + text.size();
    auto parsed = std::from_chars(text.data(), end, value);
    require(parsed.ec == std::errc{} && parsed.ptr == end, "Livox 原始 timebase 无效");
    return value;
}

u64 exportBase(LivoxBasis basis, const string &id, u64 ordinal, std::optional<ns> header,
               u64 original, Json &layout) {
    if (basis == LivoxBasis::Original) {
        layout.erase(originalKey);
        return original;
    }
    if (!usable(header))
        throw Error(2, "export", "ROS Header 缺失、为负或超出逐点时间范围，无法使用该基准",
                    id, to_string(ordinal));
    // Also works with readers that hard-code timebase + offset_time for Livox.
    layout[originalKey] = to_string(original);
    return u64(*header);
}

Json previewLivox(Source &s, const Json &mapping) {
    Json result = Json::object();
    for (const auto &c : mapping.at("channels")) {
        if (!c.at("enabled"))
            continue;
        const auto &t = s.find(c.at("topic"), c.at("type"), c.value("stream_key", ""));
        if (t.kind != Kind::Livox || t.rows.empty())
            continue;
        auto &preview = result[c.at("id").get<string>()];
        LivoxCheck check;
        auto basis = LivoxBasis::Original;
        auto n = t.rows.size();
        for (auto i : std::set<size_t>{0, n / 2, n - 1}) {
            checkpoint(s.cancel);
            try {
                if (s.sbin) {
                    auto r = s.sbin->at(t.name, i);
                    basis = storedBasis(r.channel().meta);
                    check.observe(r.ordinal, r.t, r.header_ns, originalBase(r, r.layout()));
                } else {
                    auto f = decode(s, t, i, c);
                    check.observe(i, f.time, f.header, f.base.value());
                }
            } catch (const Error &e) {
                if (e.code == 6)
                    throw;
                // An unreadable sample must not prevent exporting other channels or ranges.
                preview["error"] = e.what();
                break;
            }
        }
        preview["check"] = check.report(basis);
    }
    return result;
}
} // namespace studio
