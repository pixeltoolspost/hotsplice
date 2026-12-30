// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "picture.hpp"
#include <string_view>

namespace patch {
class File;
struct Span;

namespace vc3 {
// 1440 or 960 stored columns shown as 1920 or 1280.
bool thin_raster(uint16_t width,uint16_t height);
bool supported_raster(PictureCodec codec,uint16_t width,uint16_t height);
// The stored columns of a coding unit. Adobe Media Encoder labels a thin raster with its display width.
uint16_t stored_width(uint32_t cid,uint16_t labelled);
// The rows in one coding unit. Some writers label a field with the height of the whole frame.
uint16_t unit_rows(uint32_t cid,uint16_t labelled);
PictureFacts read_sample(const File& file,Span packet,PictureCodec expected,uint16_t width,uint16_t height,
                         bool fields);
bool supported_rate(const PictureFacts& picture,uint32_t scale,uint32_t delta);
std::string_view profile(const PictureFacts& picture);
}
}
