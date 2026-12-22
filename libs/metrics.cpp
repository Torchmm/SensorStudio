#include "codecs.hpp"
#include <opencv2/imgproc.hpp>
#include <opencv2/features2d.hpp>
#include <cmath>
namespace studio {
namespace {
cv::Mat rgb(const Image &im) {
    int type = im.encoding == "mono8" ? CV_8UC1 : CV_8UC3;
    cv::Mat pixels(im.height, im.width, type, const_cast<Byte *>(im.pixels.data()), im.stride);
    if (im.encoding == "rgb8")
        return pixels;
    cv::Mat out;
    cv::cvtColor(pixels, out, type == CV_8UC1 ? cv::COLOR_GRAY2RGB : cv::COLOR_BGR2RGB);
    return out;
}
cv::Mat blur(const cv::Mat &x) {
    cv::Mat y;
    cv::GaussianBlur(x, y, {11, 11}, 1.5);
    return y;
}
double similarity(const cv::Mat &a, const cv::Mat &b) {
    // Process with a 5-row halo so the Gaussian window crosses tile boundaries.
    double total = 0;
    for (int y = 0; y < a.rows; y += 128) {
        int lo = std::max(y - 5, 0), end = std::min(y + 128, a.rows),
            hi = std::min(end + 5, a.rows);
        cv::Mat x, z;
        a.rowRange(lo, hi).convertTo(x, CV_64F);
        b.rowRange(lo, hi).convertTo(z, CV_64F);
        cv::Mat u = blur(x), v = blur(z), uv = u.mul(v), sum = u.mul(u) + v.mul(v);
        cv::Mat cov = blur(x.mul(z)) - uv, var = blur(x.mul(x)) + blur(z.mul(z)) - sum;
        cv::Mat num = (2 * uv + 6.5025).mul(2 * cov + 58.5225);
        cv::Mat den = (sum + 6.5025).mul(var + 58.5225);
        cv::Mat values;
        cv::divide(num, den, values);
        total += cv::sum(values.rowRange(y - lo, end - lo))[0];
    }
    return total / a.total();
}
} // namespace
void metrics(const Image &reference, const Image &decoded, Json &item, const PreviewSink &sink,
             int d) {
    require(reference.width == decoded.width && reference.height == decoded.height,
            "comparison dimensions");
    auto src = rgb(reference), dst = rgb(decoded);
    cv::Mat x, y;
    cv::cvtColor(src, x, cv::COLOR_RGB2GRAY);
    cv::cvtColor(dst, y, cv::COLOR_RGB2GRAY);
    auto err = cv::norm(x, y, cv::NORM_L2SQR);
    item["psnr_db"] = err ? Json(10 * std::log10(65025. * x.total() / err)) : Json(nullptr);
    item["psnr_infinite"] = !err;
    item["exact_pixels"] = cv::norm(src, dst, cv::NORM_INF) == 0;
    item["ssim"] = similarity(x, y);
    auto orb = cv::ORB::create(1000);
    std::vector<cv::KeyPoint> a, b;
    cv::Mat ad, bd;
    orb->detectAndCompute(x, cv::noArray(), a, ad);
    orb->detectAndCompute(y, cv::noArray(), b, bd);
    std::vector<cv::DMatch> pairs;
    if (!ad.empty() && !bd.empty())
        cv::BFMatcher(cv::NORM_HAMMING, true).match(ad, bd, pairs);
    unsigned good = 0;
    for (auto &match : pairs)
        good += cv::norm(a[match.queryIdx].pt - b[match.trainIdx].pt) <= 2;
    item["orb"] = {
        {"source", a.size()},
        {"decoded", b.size()},
        {"matches", pairs.size()},
        {"inliers", good},
        {"inlier_pct", pairs.empty() ? Json(nullptr) : Json(100. * good / pairs.size())}};
    if (sink) {
        cv::Mat diff, heat;
        cv::absdiff(src, dst, diff);
        cv::transform(diff, heat, cv::Matx13f(8.f / 3, 8.f / 3, 8.f / 3));
        sink(d, src.data, src.step, dst.data, dst.step, heat.data, heat.step);
    }
}
} // namespace studio
