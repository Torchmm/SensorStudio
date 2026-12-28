#include "internal.hpp"
#include <slambin/orbvi.hpp>
#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>
#include <jxl/decode.h>
#include <png.h>
namespace slambin {
namespace {
u64 length(unsigned w, unsigned h, unsigned nc) {
    check(w && h && (nc == 1 || nc == 3), "image dimensions or channels");
    return product(product(w, h), nc);
}
Image makeImage(unsigned w, unsigned h, unsigned nc, Buf &&b) {
    check(length(w, h, nc) == b.size(), "image buffer size");
    return {w, h, w * nc, nc == 1 ? "mono8" : "rgb8", owned(std::move(b))};
}
struct JpegError {
    jpeg_error_mgr base{};
    std::jmp_buf recovery;
};
void jpegFailure(j_common_ptr p) {
    std::longjmp(reinterpret_cast<JpegError *>(p->err)->recovery, 1);
}
struct JpegState {
    jpeg_decompress_struct c{};
    JpegError err{};
    Buf pixels;
    ~JpegState() { jpeg_destroy_decompress(&c); }
};
Image jpegFrame(const Byte *p, size_t n) {
    // State and output live outside libjpeg's longjmp region.
    auto st = std::make_unique<JpegState>();
    auto &c = st->c;
    c.err = jpeg_std_error(&st->err.base);
    st->err.base.error_exit = jpegFailure;
    if (setjmp(st->err.recovery))
        throw std::runtime_error("SlamBin: JPEG decode");
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, p, static_cast<unsigned long>(n));
    check(jpeg_read_header(&c, TRUE) == JPEG_HEADER_OK && c.data_precision == 8, "JPEG header");
    unsigned nc = c.num_components;
    auto w = c.image_width, h = c.image_height;
    st->pixels.resize(length(w, h, nc));
    c.out_color_space = nc == 1 ? JCS_GRAYSCALE : JCS_RGB;
    check(jpeg_start_decompress(&c) && unsigned(c.output_components) == nc, "JPEG color");
    while (c.output_scanline < h) {
        JSAMPROW row = st->pixels.data() + size_t(c.output_scanline) * w * nc;
        check(jpeg_read_scanlines(&c, &row, 1) == 1, "JPEG row");
    }
    check(jpeg_finish_decompress(&c) && !st->err.base.num_warnings, "JPEG incomplete");
    return makeImage(w, h, nc, std::move(st->pixels));
}
struct PngState {
    png_image img{};
    ~PngState() { png_image_free(&img); }
};
Image pngFrame(Bytes b) {
    PngState state;
    auto &im = state.img;
    im.version = PNG_IMAGE_VERSION;
    check(png_image_begin_read_from_memory(&im, b.data(), b.size) != 0, "PNG header");
    if (b.size > 25 && b.data()[24] == 16 && b.data()[25] == 0) {
        im.format = PNG_FORMAT_LINEAR_Y;
        Buf out(product(product(im.width, im.height), 2));
        check(png_image_finish_read(&im, nullptr, out.data(), 0, nullptr) != 0, "PNG16 decode");
        return {im.width, im.height, 2 * im.width, "mono16", owned(std::move(out))};
    }
    check(!(im.format & (PNG_FORMAT_FLAG_ALPHA | PNG_FORMAT_FLAG_LINEAR)) && b.size > 24 &&
              b.data()[24] == 8,
          "only 8-bit PNG without alpha");
    unsigned nc = (im.format & PNG_FORMAT_FLAG_COLOR) ? 3 : 1;
    im.format = nc == 1 ? PNG_FORMAT_GRAY : PNG_FORMAT_RGB;
    Buf out(length(im.width, im.height, nc));
    check(png_image_finish_read(&im, nullptr, out.data(), 0, nullptr) != 0, "PNG decode");
    return makeImage(im.width, im.height, nc, std::move(out));
}
Image jxlFrame(Bytes b, const Json &a, Bytes *restored, bool bytesOnly = false) {
    auto mode = a.at("mode").get<std::string>();
    bool restore = mode == "jpeg_restore";
    check(restore || mode == "pixel_lossless" || mode == "lossy", "unsupported JXL mode");
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> dec(JxlDecoderCreate(nullptr),
                                                                  JxlDecoderDestroy);
    auto d = dec.get();
    check(d && JxlDecoderSetKeepOrientation(d, JXL_TRUE) == JXL_DEC_SUCCESS, "JXL init");
    check(JxlDecoderSubscribeEvents(d, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE |
                                           (restore ? JXL_DEC_JPEG_RECONSTRUCTION : 0)) ==
              JXL_DEC_SUCCESS,
          "JXL events");
    check(JxlDecoderSetInput(d, b.data(), b.size) == JXL_DEC_SUCCESS, "JXL input");
    JxlDecoderCloseInput(d);
    JxlBasicInfo info{};
    Buf buf;
    unsigned nc = 0;
    bool done = false, started = false;
    JxlPixelFormat fmt{1, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    for (;;) {
        auto status = JxlDecoderProcessInput(d);
        if (status == JXL_DEC_BASIC_INFO) {
            check(JxlDecoderGetBasicInfo(d, &info) == JXL_DEC_SUCCESS && !info.have_animation &&
                      !info.num_extra_channels && info.bits_per_sample == 8,
                  "unsupported JXL image");
            nc = info.num_color_channels;
            check(info.xsize == number(a, "width") && info.ysize == number(a, "height"),
                  "JXL size mismatch");
            length(info.xsize, info.ysize, nc);
            check((nc == 1 && a.at("encoding") == "mono8") ||
                      (nc == 3 && a.at("encoding") == "rgb8"),
                  "JXL pixel encoding");
            fmt.num_channels = nc;
        } else if (status == JXL_DEC_JPEG_RECONSTRUCTION ||
                   status == JXL_DEC_JPEG_NEED_MORE_OUTPUT) {
            check(restore, "unexpected JPEG reconstruction");
            size_t used = started ? buf.size() - JxlDecoderReleaseJPEGBuffer(d) : 0;
            check(buf.size() < max_frame, "restored JPEG too large");
            buf.resize(std::min<size_t>(max_frame, started ? 2 * buf.size()
                                                           : std::max<size_t>(65536, b.size)));
            check(JxlDecoderSetJPEGBuffer(d, buf.data() + used, buf.size() - used) ==
                      JXL_DEC_SUCCESS,
                  "JPEG restore buffer");
            started = true;
        } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            check(!restore && nc && !done, "missing reconstruction data");
            buf.resize(length(info.xsize, info.ysize, nc));
            check(JxlDecoderSetImageOutBuffer(d, &fmt, buf.data(), buf.size()) == JXL_DEC_SUCCESS,
                  "JXL output");
        } else if (status == JXL_DEC_FULL_IMAGE) {
            check(!done, "multiple frames");
            done = true;
        } else if (status == JXL_DEC_SUCCESS) {
            check(done && nc && !buf.empty(), "incomplete JXL");
            if (restore) {
                check(started, "missing JPEG payload");
                buf.resize(buf.size() - JxlDecoderReleaseJPEGBuffer(d));
                if (bytesOnly) {
                    check(restored && !buf.empty(), "empty JPEG payload");
                    *restored = owned(std::move(buf));
                    return {};
                }
                auto img = jpegFrame(buf.data(), buf.size());
                if (restored)
                    *restored = owned(std::move(buf));
                check(img.width == info.xsize && img.height == info.ysize, "restored JPEG size");
                return img;
            }
            return makeImage(info.xsize, info.ysize, nc, std::move(buf));
        } else
            throw std::runtime_error("SlamBin: invalid JPEG XL");
    }
}
} // namespace
Image Record::image() const { return decodePixels(stored()); }
Image Record::decodePixels(const Bytes &bytes) const {
    countDecode();
    auto k = channel().kind;
    check(k == Kind::Image || k == Kind::Jxl, "not image");
    auto a = layout();
    check((a.at("codec") == "jxl") == (k == Kind::Jxl), "image kind mismatch");
    return decodeImage(bytes, a);
}
Bytes Record::restoredJPEG() const {
    auto a = layout();
    if (a.at("codec") == "jpeg")
        return stored();
    check(channel().kind == Kind::Jxl && a.at("mode") == "jpeg_restore", "not reversible JPEG");
    return restoreJPEG(stored(), a);
}
Bytes restoreJPEG(Bytes b, const Json &a) {
    check(a.at("codec") == "jxl" && a.at("mode") == "jpeg_restore", "not reversible JPEG");
    Bytes jpeg;
    jxlFrame(b, a, &jpeg, true);
    return jpeg;
}
Image decodeImage(Bytes b, const Json &a, Bytes *restored) {
    auto codec = a.at("codec").get<std::string>();
    if (codec == "jxl") {
        check(codec == "jxl", "JXL layout");
        return jxlFrame(b, a, restored);
    }
    if (codec == "jpeg")
        return jpegFrame(b.data(), b.size);
    if (codec == "png")
        return pngFrame(b);
    if (codec == "nv12") {
        auto planes = orbvi::planes(b, a);
        const auto &y = planes.y;
        Buf rgb(length(y.width, y.height, 3));
        // BT.601 limited-range YCbCr, matching the driver's NV12 color preview.
        auto clip = [](int value) { return Byte(std::clamp((value + 128) / 256, 0, 255)); };
        for (unsigned row = 0; row < y.height; ++row) {
            auto line = y.pixels.data() + size_t(row) * y.stride;
            auto uv = planes.uv.data() + size_t(row / 2) * planes.strideUV;
            auto dest = rgb.data() + size_t(row) * y.width * 3;
            for (unsigned x = 0; x < y.width; x += 2) {
                int u = int(uv[x]) - 128, v = int(uv[x + 1]) - 128;
                for (unsigned dx = 0; dx < 2; ++dx) {
                    int l = 298 * std::max(0, int(line[x + dx]) - 16);
                    *dest++ = clip(l + 409 * v);
                    *dest++ = clip(l - 100 * u - 208 * v);
                    *dest++ = clip(l + 516 * u);
                }
            }
        }
        return makeImage(y.width, y.height, 3, std::move(rgb));
    }
    check(codec == "raw", "unsupported image codec");
    auto w = number(a, "width"), h = number(a, "height"), step = number(a, "step");
    auto enc = a.at("encoding").get<std::string>();
    auto nc = enc == "mono8" || enc == "8UC1"     ? 1u
              : enc == "mono16" || enc == "16UC1" ? 2u
              : enc.rfind("bayer_", 0) == 0       ? (enc.find("16") != std::string::npos ? 2u : 1u)
                                                  : ((enc == "rgb8" || enc == "bgr8") ? 3u : 0u);
    check(w && h && nc && product(product(w, h), nc) <= b.size && step >= w * nc &&
              product(step, h) == b.size,
          "raw image layout");
    return {w, h, step, enc, b};
}
} // namespace slambin
