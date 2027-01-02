// SPDX-License-Identifier: GPL-3.0-only
// MPEG-2 pictures in MXF, as XDCAM stores them. Most are built from their neighbors, so a repair can only swap
// whole groups. Nothing here decodes a picture.
#pragma once

#include "../internal.hpp"

namespace patch::mpeg2 {
// The limits that the MXF states about its groups. New groups have to keep them. Zero and false mean no limit.
struct Limits {
    bool closed_groups{},equal_groups{};
    uint32_t longest_group{},most_between{};
};

// The SMPTE 328M timecode that Premiere Pro, Media Encoder and Vegas put in every picture. These five bytes are all
// of it that can differ from one picture to the next.
struct StoredClock {
    uint32_t at{}; // where they are in the stored picture. Zero means that it has none.
    std::array<uint8_t,5> value{};
};

// Reads the headers of every stored picture and proves the display order that the MXF index gives.
void read_pictures(const File& file,Track& track,std::span<const std::array<uint8_t,3>> index,const Limits& limits,
                   const Callbacks& callbacks,hotsplice_phase phase,unsigned d10=0);
// Everything about whole runs of new pictures that the cut points don't settle. Takes every picture fix in stored order.
void check_edits(const Track& master,std::span<const PictureEdit> edits);
// Whether the master has a timecode inside any of the pictures that the edits replace.
// new_clocks(): for each new picture in stored order, where its own timecode is and what goes there: the bytes that the master shows at
// the same frame. Empty when the master has none. Takes edits that check_edits() accepted.
bool holds_clocks(const Track& master,std::span<const PictureEdit> edits);
std::vector<StoredClock> new_clocks(const Track& master,const PictureEdit& edit);
}
