// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstdint>

namespace patch {
class File;
struct Track;
struct Span;
namespace prores {
void read_description(Track& track);
std::array<uint8_t,6> read_frame(const File& file,Span frame,uint16_t width,uint16_t height,
                                 bool is_444,uint8_t field_type);
void read_frames(const File& file,Track& track);
bool compatible_header(const Track& master,const Track& donor);
}
}
