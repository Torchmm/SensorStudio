#pragma once
#include "source.hpp"
namespace studio {
Json analyze(Source &, const Json &map, string sensor, string time, double factor = 1.5,
             Json range = nullptr);
void eventsCSV(const Json &, const Path &);
} // namespace studio
