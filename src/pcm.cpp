// SPDX-License-Identifier: GPL-3.0-only
#include "pcm.hpp"
#include <array>
#include <stdexcept>

namespace patch {
std::vector<std::string_view> speaker_bitmap(uint32_t mask,unsigned channels) {
    constexpr std::string_view speakers[]{
        "L","R","C","LFE","Lrs","Rrs","Lc","Rc","Cs","Ls","Rs","Tc",
        "Tfl","Tfc","Tfr","Tbl","Tbc","Tbr"
    };
    if (mask>>std::size(speakers)) return {};
    std::vector<std::string_view> labels;
    for (unsigned i=0;i<std::size(speakers);++i)
        if (mask & (1u<<i)) labels.push_back(speakers[i]);
    return labels.size()==channels ? labels : std::vector<std::string_view>{};
}

std::vector<std::string_view> mov_speaker_order(uint32_t layout,unsigned channels) {
    if ((layout&0xffff)!=channels) return {};
    // Core Audio channel layout tags, in their declared physical order.
    switch (layout>>16) {
    case 100: return {"C"};
    case 101: return {"L","R"};
    case 113: return {"L","R","C"};
    case 114: return {"C","L","R"};
    case 121: return {"L","R","C","LFE","Ls","Rs"};
    case 122: return {"L","R","Ls","Rs","C","LFE"};
    case 123: return {"L","C","R","Ls","Rs","LFE"};
    case 124: return {"C","L","R","Ls","Rs","LFE"};
    case 126: return {"L","R","C","LFE","Ls","Rs","Lc","Rc"};
    case 127: return {"C","Lc","Rc","L","R","Ls","Rs","LFE"};
    case 128: return {"L","R","C","LFE","Ls","Rs","Lrs","Rrs"};
    default: return {};
    }
}

std::string_view mov_speaker_label(uint32_t label) {
    constexpr std::string_view speakers[]{
        "","L","R","C","LFE","Ls","Rs","Lc","Rc","Cs","Lsd","Rsd","Tc",
        "Tfl","Tfc","Tfr","Tbl","Tbc","Tbr"
    };
    if (label==33) return "Lrs";
    if (label==34) return "Rrs";
    return label<std::size(speakers) ? speakers[label] : std::string_view{};
}

uint64_t audio_sample_boundary(uint64_t frame,uint32_t frame_ticks,uint32_t timescale,uint32_t sample_rate) {
    if (!frame_ticks || !timescale || !sample_rate || frame>UINT64_MAX/frame_ticks)
        throw std::runtime_error("The picture position exceeds the audio timing range.");
    const auto ticks=frame*frame_ticks;
    const auto seconds=ticks/timescale;
    const auto remainder=ticks%timescale;
    const auto partial=(remainder*sample_rate+timescale/2)/timescale;
    if (seconds>(UINT64_MAX-partial)/sample_rate)
        throw std::runtime_error("The picture position exceeds the audio sample range.");
    return seconds*sample_rate+partial;
}
}
