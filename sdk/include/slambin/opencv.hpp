#pragma once
#include "reader.hpp"
#include <opencv2/core.hpp>
namespace slambin {
// Keep the wrapper, not a bare header, when deferring work. Never mutate view().
class CvImage {
    Image source;
    cv::Mat header;
    bool big;

  public:
    explicit CvImage(Image frame, bool bigEndian = false)
        : source(std::move(frame)), big(bigEndian) {
        const auto &e = source.encoding;
        int type;
        if (e == "rgb8" || e == "bgr8")
            type = CV_8UC3;
        else if (e == "mono8" || e == "8UC1" || (e.rfind("bayer_", 0) == 0 && e.back() == '8'))
            type = CV_8UC1;
        else if (e == "mono16" || e == "16UC1" || (e.rfind("bayer_", 0) == 0 && e.back() == '6'))
            type = CV_16UC1;
        else
            throw std::invalid_argument("unsupported encoding");
        if (!source.width || !source.height || source.width > INT_MAX || source.height > INT_MAX ||
            !source.pixels.data() || u64(source.height) * source.stride > source.pixels.size ||
            source.stride < u64(source.width) * CV_ELEM_SIZE(type))
            throw std::invalid_argument("invalid image layout");
        header = cv::Mat(int(source.height), int(source.width), type,
                         const_cast<Byte *>(source.pixels.data()), source.stride);
    }
    const cv::Mat &view() const { return header; }
    const std::string &encoding() const { return source.encoding; }
    bool bigEndian() const { return big; }
    cv::Mat copy() const { return header.clone(); }
};
} // namespace slambin
