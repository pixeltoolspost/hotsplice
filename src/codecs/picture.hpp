// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace patch {
enum class PictureCodec { ProRes, DnxHD, DnxHR, CineForm, H264, H265, Mpeg2, AvcIntra, Jpeg2000 };
// VC-3 4:4:4 can permit a colour transform in its header and then flag it in each macroblock. FFmpeg flags
// every macroblock and stores YCbCr. Resolve flags none and stores RGB, which is AdaptiveRgb444. Rgb444
// is RGB whose header doesn't permit the transform.
enum class PictureChroma { Yuv420, Yuv422, Yuv444, Rgb444, AdaptiveRgb444 };
enum class PictureScan { Progressive, TopFieldFirst, BottomFieldFirst };

struct PictureFacts {
    PictureCodec codec{PictureCodec::ProRes};
    PictureChroma chroma{PictureChroma::Yuv422};
    PictureScan scan{PictureScan::Progressive};
    uint16_t width{}, height{};
    // Zero denotes a depth not signaled by the coding unit.
    uint8_t depth{};
    uint8_t alpha_mode{};
    // DNx colour volume: 0 for BT.709 and BT.601, 1 for BT.2020 non-constant luminance.
    uint8_t color_volume{};
    uint32_t cid{};
    uint32_t unit_bytes{};
    bool mbaff{}; // interlaced macroblocks inside one full-frame coding unit
    bool display_width_label{}; // a thin DNxHD raster labelled 1920 or 1280 wide
    bool frame_height_label{}; // DNxHD fields labelled with the height of the whole frame

    bool is_rgb() const { return chroma==PictureChroma::Rgb444 || chroma==PictureChroma::AdaptiveRgb444; }
    bool is_444() const { return chroma==PictureChroma::Yuv444 || is_rgb(); }
    bool is_prores() const { return codec==PictureCodec::ProRes; }
    bool is_dnx() const { return codec==PictureCodec::DnxHD || codec==PictureCodec::DnxHR; }
    bool is_cineform() const { return codec==PictureCodec::CineForm; }
    // Codecs whose pictures can depend on each other.
    bool is_h26x() const { return codec==PictureCodec::H264 || codec==PictureCodec::H265; }
    bool operator==(const PictureFacts&) const = default;
};
}
