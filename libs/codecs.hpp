#pragma once
#include "source.hpp"
namespace studio {
struct Encoded {
    Buffer data;
    Json layout;
};
Encoded encodeImage(const Frame &, int distance);
void metrics(const Image &, const Image &, Json &, const PreviewSink &, int);
bool encodeCloud(Frame &, int level);
inline Bytes borrow(const Buffer &data) {
    return {std::shared_ptr<const Byte>(std::shared_ptr<void>{}, data.data()), data.size()};
}
} // namespace studio
