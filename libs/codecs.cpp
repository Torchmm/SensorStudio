#include "codecs.hpp"
#include <jxl/encode.h>
#include <zstd.h>
#include <chrono>
#include <cstring>

namespace studio {
Json profile(const string &preset, int distance, bool allow, int level) {
    bool original = preset == "original", lossy = preset == "balanced" || preset == "compact";
    valid(original || preset == "archive" || lossy, "unknown preset");
    valid((!lossy && distance == 0 && !allow) ||
              (lossy && allow &&
               (preset == "compact" ? distance == 3 : distance == 1 || distance == 2)),
          "distance / explicit lossy permission");
    valid(level == 1 || level == 3 || level == 6 || level == 9, "invalid Zstd level");
    return {{"preset", preset},
            {"allow_lossy_images", allow},
            {"image",
             {{"codec", original ? "preserve" : "jxl"},
              {"mode", original ? "original"
                       : lossy  ? "lossy"
                                : "auto_lossless"},
              {"distance", lossy ? Json(distance) : Json(nullptr)},
              {"keep_resolution", true},
              {"keep_all_frames", true},
              {"keep_timestamps", true}}},
            {"cloud",
             {{"codec", original ? "raw" : "byte_shuffle_zstd"},
              {"level", original ? Json(nullptr) : Json(level)},
              {"store_raw_if_larger", true}}},
            {"imu", {{"codec", "raw"}, {"layout", "<q6d"}}}};
}
bool encodeCloud(Frame &f, int level) {
    auto &a = f.layout;
    auto &b = f.data;
    if (b.empty())
        return false;
    bool livox = a.contains("point_num");
    auto width = a.at(livox ? "point_num" : "width").get<u64>(),
         step = livox ? u64(19) : a.at("point_step").get<u64>();
    auto line = livox ? u64(b.size()) : a.at("row_step").get<u64>();
    require(line && line <= b.size() && step && width <= line / step && b.size() % line == 0,
            "cloud layout");
    Buffer shuffled = b, packed(b.size());
    for (size_t row = 0; row < b.size(); row += line)
        for (u64 j = 0; j < step && width; j++)
            for (u64 i = 0; i < width; i++)
                shuffled[row + j * width + i] = b[row + i * step + j];
    size_t n = ZSTD_compress(packed.data(), packed.size(), shuffled.data(), shuffled.size(), level);
    if (ZSTD_isError(n) || n >= b.size())
        return false;
    Buffer inverse(b.size());
    require(ZSTD_decompress(inverse.data(), inverse.size(), packed.data(), n) == b.size() &&
                inverse == shuffled,
            "Zstd round trip");
    packed.resize(n);
    b.swap(packed);
    return true;
}
static void ok(JxlEncoderStatus st) { require(st == JXL_ENC_SUCCESS, "libjxl encoder"); }
Encoded encodeImage(const Frame &f, int distance) {
    require(distance || f.layout.value("encoding", "") != "nv12",
            "NV12: retain original planes and padding for lossless storage");
    auto im = decodeImage(borrow(f.data), f.layout);
    const bool restore = !distance && f.layout.at("codec") == "jpeg";
    require(im.encoding == "rgb8" || im.encoding == "mono8" || im.encoding == "bgr8",
            "unsupported bit depth or Bayer");
    require(distance || restore || f.layout.at("codec") == "raw", "preserve encoded source");
    unsigned nc = im.encoding == "mono8" ? 1 : 3;
    auto pitch = im.width * nc;
    std::unique_ptr<JxlEncoder, decltype(&JxlEncoderDestroy)> enc(JxlEncoderCreate(nullptr),
                                                                  JxlEncoderDestroy);
    auto e = enc.get();
    require(e != nullptr, "libjxl allocation");
    auto frame = JxlEncoderFrameSettingsCreate(e, nullptr);
    require(frame != nullptr, "libjxl frame");
    ok(JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, 4));
    Buffer pixels;
    if (restore) {
        ok(JxlEncoderStoreJPEGMetadata(e, JXL_TRUE));
        ok(JxlEncoderAddJPEGFrame(frame, f.data.data(), f.data.size()));
    } else {
        pixels.resize(u64(pitch) * im.height);
        for (unsigned y = 0; y < im.height; y++) {
            auto src = im.pixels.data() + u64(im.stride) * y;
            auto dest = pixels.data() + u64(y) * pitch;
            require(std::all_of(src + pitch, src + im.stride, [](Byte x) { return x == 0; }),
                    "non-zero row padding");
            std::memcpy(dest, src, pitch);
            if (im.encoding == "bgr8")
                for (unsigned i = 0; i < pitch; i += 3)
                    std::swap(dest[i], dest[i + 2]);
        }
        JxlBasicInfo info;
        JxlEncoderInitBasicInfo(&info);
        info.xsize = im.width;
        info.ysize = im.height;
        info.bits_per_sample = 8;
        info.num_color_channels = nc;
        info.uses_original_profile = !distance;
        ok(JxlEncoderSetBasicInfo(e, &info));
        JxlColorEncoding color;
        JxlColorEncodingSetToSRGB(&color, nc == 1);
        ok(JxlEncoderSetColorEncoding(e, &color));
        if (distance)
            ok(JxlEncoderSetFrameDistance(frame, float(distance)));
        else
            ok(JxlEncoderSetFrameLossless(frame, JXL_TRUE));
        JxlPixelFormat fmt{nc, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
        ok(JxlEncoderAddImageFrame(frame, &fmt, pixels.data(), pixels.size()));
    }
    JxlEncoderCloseInput(e);
    Buffer out(4096);
    size_t used = 0;
    for (;;) {
        auto ptr = out.data() + used;
        size_t avail = out.size() - used;
        auto st = JxlEncoderProcessOutput(e, &ptr, &avail);
        used = out.size() - avail;
        if (st == JXL_ENC_SUCCESS)
            break;
        require(st == JXL_ENC_NEED_MORE_OUTPUT && out.size() < (512ull << 20), "JXL stream output");
        out.resize(out.size() * 2);
    }
    out.resize(used);
    Json layout = {{"codec", "jxl"},
                   {"mode", restore    ? "jpeg_restore"
                            : distance ? "lossy"
                                       : "pixel_lossless"},
                   {"width", im.width},
                   {"height", im.height},
                   {"encoding", nc == 1 ? "mono8" : "rgb8"},
                   {"distance", distance},
                   {"frame_id", f.layout.value("frame_id", "")},
                   {"original_layout", f.layout}};
    if (f.layout.contains("ros_seq"))
        layout["ros_seq"] = f.layout["ros_seq"];
    if (im.stride != pitch)
        layout["zero_row_padding"] = true;
    Bytes jpeg;
    auto decoded = decodeImage(borrow(out), layout, &jpeg);
    if (restore)
        require(jpeg.size == f.data.size() && !std::memcmp(jpeg.data(), f.data.data(), jpeg.size),
                "JPEG restoration mismatch");
    else if (!distance)
        require(decoded.pixels.size == pixels.size() &&
                    !std::memcmp(decoded.pixels.data(), pixels.data(), pixels.size()),
                "pixel mismatch");
    return {std::move(out), std::move(layout)};
}
Json compare(const Frame &f, const vector<int> &distances, Cancel stop, const PreviewSink &sink) {
    auto source = decodeImage(borrow(f.data), f.layout);
    Json report = {{"source_bytes", to_string(f.data.size())},
                   {"width", source.width},
                   {"height", source.height}};
    for (int d : distances) {
        checkpoint(stop);
        valid(d >= 0 && d <= 3, "invalid distance");
        Json item = {{"distance", d}};
        try {
            auto start = std::chrono::steady_clock::now();
            auto bytes = encodeImage(f, d);
            auto split = std::chrono::steady_clock::now();
            auto payload = borrow(bytes.data);
            auto pixelStart = split;
            bool restore = bytes.layout.at("mode") == "jpeg_restore";
            if (restore) {
                payload = slambin::restoreJPEG(payload, bytes.layout);
                pixelStart = std::chrono::steady_clock::now();
            }
            auto img = decodeImage(payload, restore ? f.layout : bytes.layout);
            auto end = std::chrono::steady_clock::now();
            item["encode_verify_ms"] =
                std::chrono::duration<double, std::milli>(split - start).count();
            item["decode_ms"] = std::chrono::duration<double, std::milli>(end - split).count();
            item["pixel_decode_ms"] =
                std::chrono::duration<double, std::milli>(end - pixelStart).count();
            if (restore)
                item["jpeg_restore_ms"] =
                    std::chrono::duration<double, std::milli>(pixelStart - split).count();
            metrics(source, img, item, sink, d);
            item["mode"] = bytes.layout["mode"];
            item["bytes"] = to_string(bytes.data.size());
            item["ratio"] = double(bytes.data.size()) / f.data.size();
        } catch (std::exception &e) {
            item["unavailable"] = e.what();
        }
        report["trials"].push_back(item);
    }
    checkpoint(stop);
    report["external_slam"] = nullptr;
    return report;
}
} // namespace studio
