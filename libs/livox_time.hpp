#pragma once
#include "source.hpp"

namespace studio {
// Only the effective point origin changes. Keep the selected frame clock and offsets intact.
struct LivoxCheck {
    static constexpr u64 limit = 1000000000;
    u64 checked = 0, differing = 0, invalidHeader = 0;
    u64 originalMismatch = 0, headerMismatch = 0, peak = 0;
    bool earlier = false;
    std::optional<u64> first, firstOriginalMismatch, firstHeaderMismatch;
    void observe(u64 ordinal, ns selected, std::optional<ns> header, u64 original);
    Json report(LivoxBasis basis) const;
};

LivoxBasis storedBasis(const Json &meta);
void markBasis(Json &meta, LivoxBasis basis);
u64 originalBase(const Record &r, const Json &layout);
u64 exportBase(LivoxBasis basis, const string &id, u64 ordinal, std::optional<ns> header,
               u64 original, Json &layout);
Json previewLivox(Source &s, const Json &mapping);
} // namespace studio
