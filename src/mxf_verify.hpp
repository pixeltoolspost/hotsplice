// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "proof.hpp"

namespace patch {
struct Callbacks;

// Samples of one channel that an approved edit may change.
struct SoundChange {
    unsigned track{};          // zero-based, in programme order
    uint64_t start{},end{};    // sample frames
    unsigned channel{};
};

// Where one PCM track's samples lie in the file, in programme order.
struct StoredSound {
    struct Run { uint64_t offset,size,first,count; }; // file bytes, then samples
    unsigned channels{},frame_bytes{};
    uint64_t samples{};
    std::vector<Run> runs;
    bool d10{};
};

// These checks read the files alone. They use neither the MXF reader nor the
// layout planner, so a fault in either one cannot hide itself here.
std::vector<StoredSound> stored_mxf_sounds(const File& file,const Callbacks& callbacks);
// Every byte of the output, against the master, the fixes and the offsets that follow from both.
void verify_mxf(const File& master,const File& output,const std::vector<PictureRequest>& pictures,
                const std::vector<SoundChange>& sounds,const Callbacks& callbacks,bool reset_pse=false,bool opaque_picture=false);
}
