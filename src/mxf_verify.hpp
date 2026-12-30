// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "internal.hpp"

namespace patch {
struct Callbacks;

// Samples of one programme sound track that an approved edit may change.
struct SoundChange {
    unsigned track{};          // zero-based, in programme order
    uint64_t start{},end{};    // sample frames
    std::vector<unsigned> channels;
};

// Where one PCM track's samples lie in the file, in programme order.
struct StoredSound {
    struct Run { uint64_t offset,size,first,count; }; // file bytes, then samples
    unsigned channels{},frame_bytes{};
    uint64_t samples{};
    std::vector<Run> runs;
};

// These checks read the files alone. They use neither the MXF reader nor the
// layout planner, so a fault in either one cannot hide itself here.
std::vector<StoredSound> stored_mxf_sounds(const File& file,const Callbacks& callbacks);
void verify_mxf_picture(const File& master,const File& donor,const File& output,Range range,const Callbacks& callbacks);
void verify_mxf_sound(const File& master,const File& output,const std::vector<SoundChange>& changes,const Callbacks& callbacks);
}
