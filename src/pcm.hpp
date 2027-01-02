// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace patch {
struct PcmFormat {
    uint32_t rate{};
    unsigned channels{},bits{};
    bool floating{},big_endian{};
    std::vector<std::string_view> labels;
    bool inferred_layout=false;

    unsigned sample_bytes() const { return bits/8; }
    unsigned frame_bytes() const { return channels*sample_bytes(); }
};

std::vector<std::string_view> speaker_bitmap(uint32_t mask,unsigned channels);
std::vector<std::string_view> mov_speaker_order(uint32_t layout,unsigned channels);
std::string_view mov_speaker_label(uint32_t label);
uint64_t audio_sample_frame(uint64_t sample,uint32_t frame_ticks,uint32_t timescale,uint32_t sample_rate);
uint64_t audio_sample_boundary(uint64_t frame,uint32_t frame_ticks,uint32_t timescale,uint32_t sample_rate);
}
