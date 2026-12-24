#pragma once
#include "source.hpp"
namespace studio {
Json commonRange(Source &, const Json &channels, Json range, const string &basis = {});
struct ExportOptions {
    bool allowLossy = false;
    int quality = 0;
    string order = "source", intensity = "intensity";
    Json range = nullptr, cfg = Json::object();
    std::optional<u64> row;
    bool originalUnits = false;
    bool imuFrdToFlu = false;
};
Json extractStream(Source &, const Topic &, const Path &, const string &, const ExportOptions &);
Json inspectPoint(const Frame &, u64, std::optional<ns>);
Json estimate(Source &, const Json &, const Json &, const Json &, unsigned samples = 8,
              const AnalysisIndex * = nullptr, Progress = {});
Json analyzeSet(Source &, const Json &, string, double, Json, bool = false, ns = 0, Progress = {},
                const AnalysisIndex * = nullptr, bool timingOnly = false);
Json analyzeChannel(Source &, const Json &, string, string, double, Json, bool, ns, Progress = {},
                    const AnalysisIndex * = nullptr, bool timingOnly = false);
Json sampleCompare(Source &, const Topic &, unsigned, ns, Json range = nullptr,
                   Json cfg = Json::object(), bool scenes = false, Progress = {},
                   const vector<int> &distances = {0, 1, 2, 3}, bool benchmark = false);
void saveComparison(const Json &, const Path &);
void saveVariant(Source &, const Topic &, u64, int, const Path &);
} // namespace studio
