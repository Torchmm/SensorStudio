#pragma once
#include "codecs.hpp"
#include <slambin/fields.hpp>
namespace studio {
struct PointView : CloudFields {
    explicit PointView(const Frame &f) : CloudFields(f.layout, borrow(f.data)) {}
};
} // namespace studio
